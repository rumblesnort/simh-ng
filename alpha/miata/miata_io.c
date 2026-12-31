/* alpha_io.c: Alpha I/O and miscellaneous devices

   Copyright (c) 2006, Robert M. Supnik

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   ROBERT M SUPNIK BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   Except as contained in this notice, the name of Robert M Supnik shall not be
   used in advertising or otherwise to promote the sale, use or other dealings
   in this Software without prior written authorization from Robert M Supnik.

   rom          boot ROM
*/

#include "alpha_defs.h"
#include "alpha_sleep.h"
#include "alpha_hostfs.h"
#include "alpha_sys_defs.h"
#include "alpha_isp1020.h"
#include "alpha_mser.h"
#include "alpha_isa.h"
#include "alpha_cia.h"
#include "alpha_ev5_defs.h"
#include "sim_timer.h"
#include "sim_tmxr.h"
#include "alpha_digi.h"
#include <ctype.h>
#include <errno.h>
#include <time.h>

t_uint64 *rom = NULL;                                   /* boot ROM */
t_uint64 rom_boot_pa = ROMBASE;                         /* boot entry PA */
uint32 rom_load_sz = 0;                                 /* loaded bytes */

t_bool rom_rd (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt);
t_stat rom_ex (t_value *vptr, t_addr exta, UNIT *uptr, int32 sw);
t_stat rom_dep (t_value val, t_addr exta, UNIT *uptr, int32 sw);
t_stat rom_reset (DEVICE *dptr);
t_stat rom_boot (int32 unitno, DEVICE *dptr);
t_stat rom_attach (UNIT *uptr, CONST char *cptr);
t_stat rom_detach (UNIT *uptr);

extern UNIT cpu_unit;
extern t_uint64 *M;
extern uint32 int_req[IPL_HLVL];
extern uint32 ev5_mchk;
extern t_uint64 R[32];
extern t_uint64 PC;
extern t_uint64 ev5_paltemp[PALTEMP_SIZE];
extern TLBENT *dtlb_lookup (uint32 vpn);

/* 21172 CIA / 21174 Pyxis Core Logic Chipset State */

uint32 cia_rev = 0x00000102;                            /* Pyxis rev 2 (MiataGL clean silicon) */
uint32 cia_pci_lat = 0;
uint32 cia_ctrl = 0;
uint32 cia_cnfg = 0;
uint32 cia_hae_mem = 0;
uint32 cia_hae_io = 0;
uint32 cia_cfg = 0;
uint32 cia_cack_en = 0;
uint32 cia_diag = 0;
uint32 cia_diag_check = 0;
uint32 cia_perf_mon = 0;
uint32 cia_perf_ctl = 0;
uint32 cia_cpu_err0 = 0;
uint32 cia_cpu_err1 = 0;
uint32 cia_err = 0;
uint32 cia_stat = 0;
uint32 cia_err_mask = 0;
uint32 cia_syn = 0;
uint32 cia_mem_err0 = 0;
uint32 cia_mem_err1 = 0;
uint32 cia_pci_err0 = 0;
uint32 cia_pci_err1 = 0;
uint32 cia_pci_err2 = 0;

/* Memory Controller CSRs */
uint32 cia_mcr = 0;
uint32 cia_mba[8] = { 0 };
uint32 cia_mbm[4] = { 0 };

/* PCI DMA Windows 0..3 */
uint32 cia_wbase[4] = { 0 };
uint32 cia_wmask[4] = { 0 };
uint32 cia_tbase[4] = { 0 };
uint32 cia_wdac = 0;

/* Pyxis Interrupt Controller CSRs */
t_uint64 pyxis_int_req = 0;
t_uint64 pyxis_int_level = 0;
t_uint64 pyxis_int_mask = 0;
t_uint64 pyxis_int_hilo = 0;
t_uint64 pyxis_int_route = 0;
t_uint64 pyxis_gpo = 0;
uint32 pyxis_int_cnfg = 0;
t_uint64 pyxis_rt_count = 0;
uint32 pyxis_int_time = 0;
uint32 pyxis_iic_ctrl = 0;

t_bool cia_rd (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool cia_wr (t_uint64 pa, t_uint64 val, uint32 lnt);
t_stat cia_reset (DEVICE *dptr);

DIB cia_dib = {
    CIA_BASE, CIA_END, &cia_rd, &cia_wr, 0
    };

UNIT cia_unit = { UDATA (NULL, 0, 0) };

REG cia_reg[] = {
    { HRDATA (REV, cia_rev, 32) },
    { HRDATA (PCI_LAT, cia_pci_lat, 32) },
    { HRDATA (CTRL, cia_ctrl, 32) },
    { HRDATA (CNFG, cia_cnfg, 32) },
    { HRDATA (HAE_MEM, cia_hae_mem, 32) },
    { HRDATA (HAE_IO, cia_hae_io, 32) },
    { HRDATA (CFG, cia_cfg, 32) },
    { HRDATA (CACK_EN, cia_cack_en, 32) },
    { HRDATA (DIAG, cia_diag, 32) },
    { HRDATA (DIAG_CHECK, cia_diag_check, 32) },
    { HRDATA (ERR, cia_err, 32) },
    { HRDATA (STAT, cia_stat, 32) },
    { HRDATA (ERR_MASK, cia_err_mask, 32) },
    { HRDATA (SYN, cia_syn, 32) },
    { HRDATA (MEM_ERR0, cia_mem_err0, 32) },
    { HRDATA (MEM_ERR1, cia_mem_err1, 32) },
    { HRDATA (PCI_ERR0, cia_pci_err0, 32) },
    { HRDATA (PCI_ERR1, cia_pci_err1, 32) },
    { HRDATA (PCI_ERR2, cia_pci_err2, 32) },
    { HRDATA (MCR, cia_mcr, 32) },
    { BRDATA (MBA, cia_mba, 16, 32, 8) },
    { BRDATA (MBM, cia_mbm, 16, 32, 4) },
    { BRDATA (WBASE, cia_wbase, 16, 32, 4) },
    { BRDATA (WMASK, cia_wmask, 16, 32, 4) },
    { BRDATA (TBASE, cia_tbase, 16, 32, 4) },
    { HRDATA (WDAC, cia_wdac, 32) },
    { HRDATA (PYXIS_INT_REQ, pyxis_int_req, 64) },
    { HRDATA (PYXIS_INT_LVL, pyxis_int_level, 64) },
    { HRDATA (PYXIS_INT_MASK, pyxis_int_mask, 64) },
    { HRDATA (PYXIS_INT_HILO, pyxis_int_hilo, 64) },
    { HRDATA (PYXIS_INT_ROUTE, pyxis_int_route, 64) },
    { HRDATA (PYXIS_GPO, pyxis_gpo, 64) },
    { HRDATA (PYXIS_INT_CNFG, pyxis_int_cnfg, 32) },
    { HRDATA (PYXIS_RT_COUNT, pyxis_rt_count, 64) },
    { HRDATA (PYXIS_INT_TIME, pyxis_int_time, 32) },
    { HRDATA (PYXIS_IIC_CTRL, pyxis_iic_ctrl, 32) },
    { NULL }
    };

#define CIA_DBG_ISP     0x0001u
#define CIA_DBG_CCB     0x0002u
#define CIA_DBG_RTC     0x0004u
#define CIA_DBG_IRQ     0x0008u
#define CIA_DBG_IO      0x0010u
#define CIA_DBG_PCI     0x0020u

DEBTAB cia_deb[] = {
    { "ISP", CIA_DBG_ISP, "QLogic ISP1020 SCSI mailbox & IOCB activity" },
    { "CCB", CIA_DBG_CCB, "SRM Console Callback interceptions" },
    { "RTC", CIA_DBG_RTC, "MC146818 RTC register accesses" },
    { "IRQ", CIA_DBG_IRQ, "Pyxis interrupt controller activity" },
    { "IO",  CIA_DBG_IO,  "ISA PIT/PIC/Port61/EB164 I/O accesses" },
    { "PCI", CIA_DBG_PCI, "PCI configuration space accesses" },
    { NULL, 0 }
    };

static const char *cia_description (DEVICE *dptr)
{
(void) dptr;
return "DECchip 21174 (Pyxis) core logic chipset, PCI0 host bridge & DEC 21152 PCI-to-PCI bridge";
}

static MTAB cia_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "DECchip 21174 (Pyxis) Core Logic", NULL,
      NULL, NULL, NULL, "Display core logic chipset" },
    { MTAB_XTD|MTAB_VDV, 0, "DEC 21152 P2P (PCI0->PCI1)", NULL,
      NULL, NULL, NULL, "Display PCI-to-PCI bridge" },
    { MTAB_XTD|MTAB_VDV, 0, "S/N=PY17400101", NULL,
      NULL, NULL, NULL, "Display chipset serial number" },
    { 0 }
    };

DEVICE cia_dev = {
    "CIA", &cia_unit, cia_reg, cia_mod,
    1, 16, 16, 1, 16, 64,
    NULL, NULL, &cia_reset,
    NULL, NULL, NULL,
    &cia_dib, DEV_DIB | DEV_DEBUG, 0, cia_deb,
    NULL, NULL, NULL, NULL, NULL, &cia_description
    };

/* ROM data structures

   rom_dev      ROM device descriptor
   rom_unit     ROM units
   rom_reg      ROM register list
*/

DIB rom_dib = {
    ROMBASE, ROMBASE + ROMSIZE, &rom_rd, &rom_wr, 0
    };

UNIT rom_unit = {
    UDATA (NULL, UNIT_FIX+UNIT_BINK+UNIT_ATTABLE+UNIT_ROABLE, ROMSIZE)
    };

REG rom_reg[] = {
    { HRDATA (BOOT_PA, rom_boot_pa, 64) },
    { HRDATA (LOAD_SZ, rom_load_sz, 32) },
    { NULL }
    };

static const char *rom_description (DEVICE *dptr)
{
(void) dptr;
return "Digital PWS Miata 64MB SRM / console Flash ROM window";
}

static MTAB rom_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Miata SRM Flash ROM", NULL,
      NULL, NULL, NULL, "Display ROM model" },
    { MTAB_XTD|MTAB_VDV, 0, "PA 0xFFFC000000..0xFFFFFFFFFF", NULL,
      NULL, NULL, NULL, "Display ROM physical address window" },
    { 0 }
    };

DEVICE rom_dev = {
    "ROM", &rom_unit, rom_reg, rom_mod,
    1, 16, 24, 8, 16, 64,
    &rom_ex, &rom_dep, &rom_reset,
    &rom_boot, &rom_attach, &rom_detach,
    &rom_dib, DEV_DIB, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
    };

/* ReadIO - read IO space

   Inputs:
        pa      =       physical address
        *dat    =       pointer to data
        lnt     =       length (BWLQ)
   Output:
        TRUE if read succeeds, else FALSE
*/

extern uint32 pal_type;
uint32 pci_mem_rd (uint32 addr, uint32 lnt);
void pci_mem_wr (uint32 addr, uint32 val, uint32 lnt);

t_bool ReadIO (t_uint64 pa, t_uint64 *dat, uint32 lnt)
{
DEVICE *dptr;
uint32 i;

if (alpha_hostfs_read (pa, dat, lnt))
    return TRUE;

/* OS QUIRK (Windows NT 4.0 Alpha HALEB164.DLL / TGA.DLL): maps DEC 21030
 * dense PCI memory via PA 0xFE_0000_0000..0xFE_FFFF_FFFF in addition to CIA
 * dense PCI memory (0x86_0000_0000). Split 64-bit LDQ into two 32-bit reads. */
if (pal_type == PAL_NT && pa >= 0x000000FE00000000ULL && pa < 0x000000FF00000000ULL) {
    uint32 paddr = (uint32) (pa & M32);
    if (lnt == L_QUAD) {
        t_uint64 lo = (t_uint64) pci_mem_rd (paddr, L_LONG);
        t_uint64 hi = (t_uint64) pci_mem_rd (paddr + 4u, L_LONG);
        *dat = lo | (hi << 32);
        }
    else {
        *dat = (t_uint64) pci_mem_rd (paddr, lnt);
        }
    return TRUE;
    }

for (i = 0; sim_devices[i] != NULL; i++) {
    dptr = sim_devices[i];
    if (dptr->flags & DEV_DIB) {
        DIB *dibp = (DIB *) dptr->ctxt;
        if ((pa >= dibp->low) && (pa < dibp->high))
            return dibp->read (pa, dat, lnt);
        }
    }
sim_debug (CIA_DBG_PCI, &cia_dev, "unmapped ReadIO pa=0x%010llX lnt=%u\n",
           (unsigned long long) pa, lnt);
return FALSE;
}

/* WriteIO - write register space

   Inputs:
        ctx     =       CPU context
        pa      =       physical address
        val     =       data to write, right justified in 64b quadword
        lnt     =       length (BWLQ)
   Output:
        TRUE if write succeeds, else FALSE
*/

t_bool WriteIO (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
DEVICE *dptr;
uint32 i;

if (alpha_hostfs_write (pa, dat, lnt))
    return TRUE;

/* OS QUIRK (Windows NT 4.0 Alpha HALEB164.DLL / TGA.DLL): maps DEC 21030
 * dense PCI memory via PA 0xFE_0000_0000..0xFE_FFFF_FFFF in addition to CIA
 * dense PCI memory (0x86_0000_0000). Split 64-bit STQ into two 32-bit writes. */
if (pal_type == PAL_NT && pa >= 0x000000FE00000000ULL && pa < 0x000000FF00000000ULL) {
    uint32 paddr = (uint32) (pa & M32);
    if (lnt == L_QUAD) {
        pci_mem_wr (paddr, (uint32) (dat & M32), L_LONG);
        pci_mem_wr (paddr + 4u, (uint32) ((dat >> 32) & M32), L_LONG);
        }
    else {
        pci_mem_wr (paddr, (uint32) (dat & M32), lnt);
        }
    return TRUE;
    }

for (i = 0; sim_devices[i] != NULL; i++) {
    dptr = sim_devices[i];
    if (dptr->flags & DEV_DIB) {
        DIB *dibp = (DIB *) dptr->ctxt;
        if ((pa >= dibp->low) && (pa < dibp->high))
            return dibp->write (pa, dat, lnt);
        }
    }
sim_debug (CIA_DBG_PCI, &cia_dev, "unmapped WriteIO pa=0x%010llX dat=0x%llX lnt=%u\n",
           (unsigned long long) pa, (unsigned long long) dat, lnt);
return FALSE;
}

/* Boot ROM read */

t_bool rom_rd (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
uint32 sc, rg = ((uint32) ((pa - ROMBASE) & (ROMSIZE - 1))) >> 3;

switch (lnt) {

    case L_BYTE:
        sc = (((uint32) pa) & 7) * 8;
        *val = (rom[rg] >> sc) & M8;
        break;

    case L_WORD:
        sc = (((uint32) pa) & 6) * 8;
        *val = (rom[rg] >> sc) & M16;
        break;

    case L_LONG:
        if (pa & 4) *val = (rom[rg] >> 32) & M32;
        else *val = rom[rg] & M32;
        break;

    case L_QUAD:
        *val = rom[rg];
        break;
        }

return TRUE;
}

/* Boot ROM write */

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
uint32 sc, rg = ((uint32) ((pa - ROMBASE) & (ROMSIZE - 1))) >> 3;

switch (lnt) {

    case L_BYTE:
        sc = (((uint32) pa) & 7) * 8;
        rom[rg] = (rom[rg] & ~(((t_uint64) M8) << sc)) | (((t_uint64) (val & M8)) << sc);
        break;

    case L_WORD:
        sc = (((uint32) pa) & 6) * 8;
        rom[rg] = (rom[rg] & ~(((t_uint64) M16) << sc)) | (((t_uint64) (val & M16)) << sc);
        break;

    case L_LONG:
        if (pa & 4) rom[rg] = ((t_uint64) (rom[rg] & M32)) | (((t_uint64) (val & M32)) << 32);
        else rom[rg] = (rom[rg] & ~((t_uint64) M32)) | ((t_uint64) val & M32);
        break;

    case L_QUAD:
        rom[rg] = val;
        break;
        }

return TRUE;
}

/* ROM examine */

t_stat rom_ex (t_value *vptr, t_addr exta, UNIT *uptr, int32 sw)
{
uint32 addr = (uint32) exta;

if (vptr == NULL) return SCPE_ARG;
if (addr >= ROMSIZE) return SCPE_NXM;
*vptr = rom[addr >> 3];
return SCPE_OK;
}

/* ROM deposit */

t_stat rom_dep (t_value val, t_addr exta, UNIT *uptr, int32 sw)
{
uint32 addr = (uint32) exta;

if (addr >= ROMSIZE) return SCPE_NXM;
rom[addr >> 3] = val;
return SCPE_OK;
}

/* ROM reset */

t_stat rom_reset (DEVICE *dptr)
{
if (rom == NULL) rom = (t_uint64 *) calloc (ROMSIZE >> 3, sizeof (t_uint64));
if (rom == NULL) return SCPE_MEM;
return SCPE_OK;
}

/* Helper to read 32b / 64b from ROM offset */

static uint32 rom_get_l (uint32 off)
{
t_uint64 val = 0;
rom_rd (ROMBASE + off, &val, L_LONG);
return (uint32) (val & M32);
}

static t_uint64 rom_get_q (uint32 off)
{
t_uint64 val = 0;
rom_rd (ROMBASE + off, &val, L_QUAD);
return val;
}

/* ROM attach - load firmware file into ROM buffer */

t_stat rom_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
int32 c;
uint32 off = 0;

if (rom == NULL) {
    r = rom_reset (&rom_dev);
    if (r != SCPE_OK) return r;
    }
uptr->flags = uptr->flags | UNIT_RO;
r = attach_unit (uptr, cptr);
if (r != SCPE_OK) return r;
memset (rom, 0, ROMSIZE);
while ((c = getc (uptr->fileref)) != EOF) {
    if (off >= ROMSIZE) break;
    rom_wr (ROMBASE + off, (t_uint64) (c & M8), L_BYTE);
    off++;
    }
rom_load_sz = off;
rom_boot_pa = ROMBASE;
return SCPE_OK;
}

/* ROM detach */

t_stat rom_detach (UNIT *uptr)
{
return detach_unit (uptr);
}

/* ROM bootstrap - check for DEC Alpha ROM header (0xEA030001) at 0x0 or 0x200;
   if found, copy payload to destination physical RAM address and hand off via SROM;
   otherwise hand off directly to ROMBASE. */

t_stat rom_boot (int32 unitno, DEVICE *dptr)
{
uint32 hdr_off = 0, i;
t_bool has_hdr = FALSE;

if (rom == NULL) return SCPE_UNATT;
if ((rom_get_l (0x00) == ALPHA_ROM_MAGIC0) &&
    (rom_get_l (0x04) == ALPHA_ROM_MAGIC1)) {
    hdr_off = 0x00;
    has_hdr = TRUE;
    }
else if ((rom_get_l (0x200) == ALPHA_ROM_MAGIC0) &&
         (rom_get_l (0x204) == ALPHA_ROM_MAGIC1)) {
    hdr_off = 0x200;
    has_hdr = TRUE;
    }

if (has_hdr) {
    uint32 hsize = rom_get_l (hdr_off + 0x08);
    uint32 img_sz = rom_get_l (hdr_off + 0x10);
    t_uint64 dest_pa = rom_get_q (hdr_off + 0x18) & PA_MASK;
    uint32 pay_off = hdr_off + hsize;

    if ((hsize < ALPHA_ROM_HDR_MIN) || (hsize > ALPHA_ROM_HDR_MAX))
        return SCPE_FMT;
    if ((pay_off + img_sz) > ROMSIZE)
        return SCPE_FMT;
    for (i = 0; i < img_sz; i++) {
        t_uint64 b = 0;
        if (!ADDR_IS_MEM (dest_pa + i)) return SCPE_NXM;
        rom_rd (ROMBASE + pay_off + i, &b, L_BYTE);
        WritePB (dest_pa + i, b);
        }
    rom_boot_pa = dest_pa;
    pal_srom_init (dest_pa, MEMSIZE);
    return SCPE_OK;
    }

rom_boot_pa = ROMBASE;
pal_srom_init (ROMBASE, MEMSIZE);
return SCPE_OK;
}

/* ======================================================================
   21172 CIA / 21174 Pyxis Core Logic Chipset & PCI/ISA Fabric (Milestone 3)
   ====================================================================== */

extern uint32 pal_type;

/* OS quirk: Windows NT HALEB164.DLL uses EB164 24-bit PLD IRQ mask/summary
 * at I/O ports 0x804..0x806 (1=masked on write, active&~mask on read;
 * bit 4 = SIO 8259A cascade, other bits = PCI IRQ 16+bit). */
static uint8 eb164_irq_mask[3] = { 0xFF, 0xFF, 0xFF };

/* [EB164] [28F008SA] OS quirk: Windows NT HALEB164.DLL reads/writes ARC
 * environment variables (SYSTEMPARTITION, OSLOADER, etc.) from an 8 KB Intel
 * 28F008SA Flash/NVRAM window at ISA/PCI memory 0x000F0000..0x000F1FFF
 * (ID 0x89/0xA2, ARC NVRAM header magic 0x06201993, 3 KB checksummed block). */
#define EB164_NVRAM_BASE        0x000F0000u
#define EB164_NVRAM_SIZE        0x00002000u
static uint8 eb164_nvram[EB164_NVRAM_SIZE];
static uint8 eb164_flash_mode = 0xFFu;                  /* 0xFF=array, 0x90=ID, 0x70=status, 0x40=prog, 0x20=erase */
static uint8 eb164_flash_stat = 0x80u;                  /* Ready, no error */

static void eb164_nvram_init (void)
{
static const char *const env_init[] = {
    "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)",
    "OSLOADER=scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe",
    "OSLOADPARTITION=scsi(0)disk(0)rdisk(0)partition(1)",
    "OSLOADFILENAME=\\WINNT",
    "OSLOADOPTIONS=",
    "LOADIDENTIFIER=Windows NT Server Version 4.00",
    "CONSOLEIN=multi(0)key(0)keyboard(0)",
    "CONSOLEOUT=multi(0)video(0)monitor(0)",
    "AUTOLOAD=NO",
    "COUNTDOWN=5",
    NULL
    };
uint32 pos = 0x0020u, sum = 0, csum, i;

memset (eb164_nvram, 0, sizeof (eb164_nvram));
eb164_nvram[0x00] = 0x93u; eb164_nvram[0x01] = 0x19u;
eb164_nvram[0x02] = 0x20u; eb164_nvram[0x03] = 0x06u;   /* Magic 0x06201993 */
eb164_nvram[0x04] = 0x01u;                              /* Version = 1 */
eb164_nvram[0x0A] = 0x20u; eb164_nvram[0x0B] = 0x00u;   /* EnvOffset = 0x0020 */
eb164_nvram[0x0C] = 0x00u; eb164_nvram[0x0D] = 0x08u;   /* EnvEnd = 0x0800 */
for (i = 0; env_init[i] != NULL; i++) {
    uint32 len = (uint32) strlen (env_init[i]) + 1u;
    if (pos + len < 0x0800u) {
        memcpy (eb164_nvram + pos, env_init[i], len);
        pos += len;
        }
    }
for (i = 0; i < 0x0BFCu; i++) {
    uint32 carry = (sum >> 31) & 1u;
    sum = (sum << 1) + eb164_nvram[i] + carry;
    }
csum = ~sum;
eb164_nvram[0x0BFC] = (uint8) (csum & 0xFFu);
eb164_nvram[0x0BFD] = (uint8) ((csum >> 8) & 0xFFu);
eb164_nvram[0x0BFE] = (uint8) ((csum >> 16) & 0xFFu);
eb164_nvram[0x0BFF] = (uint8) ((csum >> 24) & 0xFFu);
eb164_flash_mode = 0xFFu;
eb164_flash_stat = 0x80u;
}

static uint8 eb164_flash_rd (uint32 off)
{
if (eb164_flash_mode == 0x90u)
    return (off & 1u) ? 0xA2u : 0x89u;                  /* Intel 28F008SA ID */
if (eb164_flash_mode == 0x70u)
    return eb164_flash_stat;
return (off < EB164_NVRAM_SIZE) ? eb164_nvram[off] : 0xFFu;
}

static void eb164_flash_wr (uint32 off, uint8 val)
{
if (eb164_flash_mode == 0x40u || eb164_flash_mode == 0x10u) {
    if (off < EB164_NVRAM_SIZE)
        eb164_nvram[off] = val;
    eb164_flash_stat = 0x80u;
    eb164_flash_mode = 0x70u;
    return;
    }
if (eb164_flash_mode == 0x20u && val == 0xD0u) {
    memset (eb164_nvram, 0xFF, sizeof (eb164_nvram));
    eb164_flash_stat = 0x80u;
    eb164_flash_mode = 0x70u;
    return;
    }
switch (val) {
    case 0xFFu: eb164_flash_mode = 0xFFu; break;        /* Read Array */
    case 0x90u: eb164_flash_mode = 0x90u; break;        /* Read ID */
    case 0x70u: eb164_flash_mode = 0x70u; break;        /* Read Status */
    case 0x50u: eb164_flash_stat = 0x80u; break;        /* Clear Status */
    case 0x40u:
    case 0x10u: eb164_flash_mode = 0x40u; break;        /* Byte Program */
    case 0x20u: eb164_flash_mode = 0x20u; break;        /* Block Erase Setup */
    default:    eb164_flash_mode = 0xFFu; break;
    }
}

static uint32 eb164_pld_pending (void)
{
uint32 mask24 = (uint32) eb164_irq_mask[0] |
                ((uint32) eb164_irq_mask[1] << 8) |
                ((uint32) eb164_irq_mask[2] << 16);
uint32 req24 = (uint32) ((pyxis_int_req >> 8) & 0xFFFFFFu);
if (pyxis_int_req & (1ULL << 7))
    req24 |= (1u << 4);
return req24 & ~mask24;
}

static void pyxis_eval_irq (void)
{
t_uint64 pend = pyxis_int_req & pyxis_int_mask;
if (pal_type == PAL_NT) {
    if (eb164_pld_pending () != 0u)
        int_req[1] = int_req[1] | 1;
    else int_req[1] = int_req[1] & ~1u;
    }
else {
    if (pend & ~1ULL)
        int_req[1] = int_req[1] | 1;
    else int_req[1] = int_req[1] & ~1u;
    }
if (pend & 1ULL)
    int_req[0] = int_req[0] | 1;
else int_req[0] = int_req[0] & ~1u;
alpha_irq_dirty = 1u;
sim_debug (CIA_DBG_IRQ, &cia_dev,
           "pyxis_eval_irq req=0x%016llX mask=0x%016llX pend=0x%016llX int_req[0..1]=%u,%u\n",
           (unsigned long long) pyxis_int_req, (unsigned long long) pyxis_int_mask,
           (unsigned long long) pend, int_req[0], int_req[1]);
}

void pyxis_set_irq (uint32 bit, t_bool active)
{
t_uint64 mask = ((t_uint64) 1u) << (bit & 63);
if (active) {
    pyxis_int_level = pyxis_int_level | mask;
    pyxis_int_req = pyxis_int_req | mask;
    }
else {
    pyxis_int_level = pyxis_int_level & ~mask;
    pyxis_int_req = pyxis_int_req & ~mask;
    }
sim_debug (CIA_DBG_IRQ, &cia_dev, "pyxis_set_irq bit=%u active=%d req=0x%016llX lvl=0x%016llX mask=0x%016llX\n",
           bit, active, (unsigned long long) pyxis_int_req, (unsigned long long) pyxis_int_level,
           (unsigned long long) pyxis_int_mask);
pyxis_eval_irq ();
}

/* Map a PCI device's Interrupt Line (cfg3c) to a Pyxis IRQ bit (0..31).
   SRM/Tru64/BSD write (bit - 8) in 0..23; Linux Miata writes (16 + bit) in 24..47. */
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit)
{
if (pal_type == PAL_NT) {
    /* OS quirk: Windows NT HALEB164.DLL maps PCI Interrupt Line (cfg3c, 1-based)
     * via GetInterruptVector (vector = cfg3c + 0x63) and EnablePciInterrupt
     * (EB164 PLD bit = vector - 0x64 = cfg3c - 1) onto I/O ports 0x804..0x806. */
    if (cfg3c >= 1u && cfg3c <= 24u)
        return (cfg3c - 1u) + 8u;
    return default_bit;
    }
uint32 lbit = (cfg3c >= 16u) ? ((cfg3c & 0x3Fu) - 16u) : 64u;
if (lbit >= 8u && lbit < 32u)
    return lbit;
if ((cfg3c & 0x3Fu) != 0)
    return (cfg3c & 0x3Fu) + 8u;
return default_bit;
}

/* Assert/deassert a PCI IRQ and track the asserted Pyxis bit so masking
   inside handle_level_irq or cfg[0x3C] updates never strand pyxis_int_level. */
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active)
{
if (!active) {
    if (*asserted_bit < 64u) {
        pyxis_set_irq (*asserted_bit, FALSE);
        *asserted_bit = 64u;
        }
    return;
    }
{
    uint32 irq_bit = pyxis_resolve_pci_irq (cfg3c, default_bit);
    if (*asserted_bit < 64u && *asserted_bit != irq_bit)
        pyxis_set_irq (*asserted_bit, FALSE);
    *asserted_bit = irq_bit;
    pyxis_set_irq (irq_bit, TRUE);
    }
}

static void cia_record_master_abort (uint32 pci_addr)
{
cia_err = cia_err | CIA_ERR_RCVD_MAS_ABT | CIA_ERR_VALID;
cia_pci_err1 = pci_addr;
}

static uint32 cia_calc_mba0 (t_uint64 memsize)
{
/* 21174 Pyxis MC_BCR0: bit 0 = enable, bits <3:1> = bank size (0=32M, 1=64M, 2=128M, 3=256M, 4=512M, 5=1024M) */
uint32 mb = (uint32) (memsize >> 20);
uint32 sz_code = 0;
uint32 tmp = mb >> 5;                                   /* mb / 32 */
while (tmp > 1u && sz_code < 7u) {
    sz_code++;
    tmp >>= 1;
    }
return (sz_code << 1) | 0x1u;
}

/* PCI Configuration Space Bus Dispatcher */

static uint8 sio_cfg[256] = {
    0x86, 0x80, 0x84, 0x04, 0x07, 0x00, 0x00, 0x02,     /* Intel 82378ZB SIO */
    0x03, 0x00, 0x01, 0x06, 0x00, 0x00, 0x00, 0x00,     /* PCI-ISA Bridge */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     /* 0x40..0x4F: ISA Control */
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x43,     /* UBCSA=0x03, UBCSB=0x43 (RTC/KBC/FDC) */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x80, 0x80, 0x80, 0x00, 0x00, 0x00, 0x00      /* 0x60..0x63: PIRQ0..3 */
    };

/* SMC FDC37C935 Ultra Super I/O Configuration & LPT1 State (0x3F0/0x3F1, 0x370/0x371, LPT 0x378) */
static uint8 superio_unlocked = 0;                      /* 0=locked, 1=key1, 2=unlocked */
static uint8 superio_idx = 0;
static uint8 superio_ldn = 0;
static uint8 superio_global[256] = { 0 };
static uint8 superio_dev_regs[10][256];
static uint8 lpt_data = 0;
static uint8 lpt_stat = 0xDF;                           /* Not busy, ack, select, no error */
static uint8 lpt_ctrl = 0x0C;                           /* Init + Select Printer */

static uint8 p2p_cfg[256] = {
    0x11, 0x10, 0x24, 0x00, 0x07, 0x00, 0x00, 0x02,     /* DEC 21152 PCI-PCI Bridge */
    0x00, 0x00, 0x04, 0x06, 0x08, 0x20, 0x01, 0x00,     /* Header Type 1 (Bridge) */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x01, 0x20, 0xF0, 0x00, 0x00, 0x00,     /* Pri=0, Sec=1, Sub=1 */
    0xF0, 0xFF, 0x00, 0x00, 0xF0, 0xFF, 0x00, 0x00
    };

static uint8 isp_cfg[256] = {
    0x77, 0x10, 0x20, 0x10, 0x07, 0x00, 0x00, 0x02,     /* QLogic ISP1020 */
    0x02, 0x00, 0x00, 0x01, 0x08, 0x20, 0x00, 0x00,     /* SCSI Controller */
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     /* BAR0 (IO), BAR1 (MEM) */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x77, 0x10, 0x01, 0x00,     /* Subsys */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00      /* Int Pin = INTA# */
    };

/* Dual 8259A PIC State (Master 0x20-0x21, Slave 0xA0-0xA1) */
typedef struct {
    uint8 icw_step;
    uint8 icw1;
    uint8 vector_base;
    uint8 icw3;
    uint8 icw4;
    uint8 imr;
    uint8 irr;
    uint8 isr;
    uint8 ocw3;
    } PIC8259;

static PIC8259 pic_master, pic_slave;
static uint8 pic_elcr[2] = { 0, 0 };

/* 8254 PIT State (Ports 0x40-0x43, Port B 0x61) */
typedef struct {
    uint16 reload;
    uint16 count;
    uint16 latch;
    uint8  mode;
    uint8  rw_mode;
    uint8  latched;
    uint8  r_msb;
    uint8  w_msb;
    uint8  out;
    } PIT_CH;

static ALPHA_PIT_CTX miata_pit = { { { 0 }, { 0 }, { 0 } }, 0, 0x0Cu };
static uint8 port_b_61 = 0;

/* MC146818 TOY RTC & CMOS NVRAM State (Ports 0x70-0x73) */
static uint8 rtc_idx = 0;
static uint8 rtc_ext_idx = 0;
static uint8 rtc_ram[256] = { 0 };
static int32 rtc_tps = 1024;

/* 16550A Dual Serial Console UART State (COM1 0x3F8 IRQ4, COM2 0x2F8 IRQ3) */
#define UART_RX_FIFO_SZ 64

typedef struct {
    uint8 rbr;
    uint8 thr;
    uint8 ier;
    uint8 iir;
    uint8 fcr;
    uint8 lcr;
    uint8 mcr;
    uint8 lsr;
    uint8 msr;
    uint8 scr;
    uint8 dll;
    uint8 dlm;
    uint8 thre_ip;
    uint8 irq;
    uint8 rx_fifo[UART_RX_FIFO_SZ];
    uint8 rx_head;
    uint8 rx_tail;
    uint8 rx_cnt;
    } UART16550;

static UART16550 com_uart[2];

static void pic_eval_irq (void);
static void isa_set_irq (uint32 irq, t_bool active);
static uint8 pic_iack (void);
static uint8 pic_rd (PIC8259 *p, uint32 off);
static void pic_wr (PIC8259 *p, uint32 off, uint8 val);
static uint8 pit_rd (uint32 port);
static void pit_wr (uint32 port, uint8 val);
static uint8 rtc_rd (uint32 port);
static void rtc_wr (uint32 port, uint8 val);
static uint8 uart_rd (uint32 idx, uint32 off);
static void uart_wr (uint32 idx, uint32 off, uint8 val);
static uint32 isp_reg_rd (uint32 off, uint32 lnt);
static void isp_reg_wr (uint32 off, uint32 val, uint32 lnt);
static void isp_eval_irq (void);

static uint32 isp_bar0 (void)
{
return ((uint32) isp_cfg[0x10]) | ((uint32) isp_cfg[0x11] << 8) |
       ((uint32) isp_cfg[0x12] << 16) | ((uint32) isp_cfg[0x13] << 24);
}

static uint32 isp_bar1 (void)
{
return ((uint32) isp_cfg[0x14]) | ((uint32) isp_cfg[0x15] << 8) |
       ((uint32) isp_cfg[0x16] << 16) | ((uint32) isp_cfg[0x17] << 24);
}

uint32 pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt)
{
/* OS quirk: Windows NT HALEB164.DLL scans EB164 PCI Bus 0 (Slot 6=PCI0/ISP1020,
 * Slot 7=PCI1/VGA, Slot 8=SIO) and does not traverse Miata's 21152 P2P bridge. */
t_bool is_p2p = (pal_type != PAL_NT) && (bus == 0) && (slot == 20) && (func == 0);
t_bool is_isp = (pal_type == PAL_NT) ? ((bus == 0) && (slot == 6) && (func == 0))
                                     : ((bus == 1) && (slot == 8) && (func == 0));
t_bool is_sio = (pal_type == PAL_NT) ? ((bus == 0) && (slot == 8) && (func == 0))
                                     : ((bus == 0) && (slot == 7) && (func == 0));

if (is_p2p) {
    uint32 r = reg & 0xFF;
    uint32 v = p2p_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) p2p_cfg[(r + 1) & 0xFF]) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) p2p_cfg[(r + 2) & 0xFF]) << 16;
        v |= ((uint32) p2p_cfg[(r + 3) & 0xFF]) << 24;
        }
    return v;
    }

if (is_isp) {
    uint32 r = reg & 0xFF;
    uint32 v = isp_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) isp_cfg[(r + 1) & 0xFF]) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) isp_cfg[(r + 2) & 0xFF]) << 16;
        v |= ((uint32) isp_cfg[(r + 3) & 0xFF]) << 24;
        }
    sim_debug (CIA_DBG_PCI, &cia_dev, "pci_cfg_rd ISP b=%u s=%u r=0x%02X -> 0x%08X\n", bus, slot, r, v);
    return v;
    }

if (is_sio) {
    uint32 r = reg & 0xFF;
    uint32 v = sio_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) sio_cfg[(r + 1) & 0xFF]) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) sio_cfg[(r + 2) & 0xFF]) << 16;
        v |= ((uint32) sio_cfg[(r + 3) & 0xFF]) << 24;
        }
    return v;
    }

if (bus == 0 && slot == 11 && func == 0 && alpha_mser_is_enabled ())
    return alpha_mser_cfg_rd (reg, lnt);
{
    t_bool tu_hit = FALSE;
    uint32 tv = tu_pci_cfg_rd (bus, slot, func, reg, lnt, &tu_hit);
    if (tu_hit) return tv;
    tv = kz_pci_cfg_rd (bus, slot, func, reg, lnt, &tu_hit);
    if (tu_hit) return tv;
    tv = ide_pci_cfg_rd (bus, slot, func, reg, lnt, &tu_hit);
    if (tu_hit) return tv;
    tv = vga_pci_cfg_rd (bus, slot, func, reg, lnt, &tu_hit);
    if (tu_hit) {
        sim_debug (CIA_DBG_PCI, &cia_dev, "pci_cfg_rd VGA b=%u s=%u r=0x%02X -> 0x%08X\n", bus, slot, reg, tv);
        return tv;
        }
}
if (reg == 0u && func == 0u)
    sim_debug (CIA_DBG_PCI, &cia_dev, "pci_cfg_rd b=%u s=%u f=%u r=0x%02X -> 0xFFFFFFFF\n",
               bus, slot, func, reg);

{
uint32 cfg_addr = ((bus & 0xFF) << 16) | ((slot & 0x1F) << 11) |
                  ((func & 0x7) << 8) | (reg & 0xFF);
/* Unpopulated slots trigger PCI Master Abort and return all 1s */
cia_record_master_abort (cfg_addr);
switch (lnt) {
    case L_BYTE: return M8;
    case L_WORD: return M16;
    default:     return M32;
    }
}
}

/*
 * Write PCI config bytes while preserving spec read-only fields:
 * - 0x00..0x03 (Vendor/Device ID), 0x08..0x0B (Rev/Class), 0x0E (Header Type)
 * - Optional [ro_lo..ro_hi] (e.g., unimplemented Expansion ROM / BARs on SIO/P2P)
 * Linux/Debian strictly validates Header Type 1 (0x01) on the DEC 21152 bridge
 * and Expansion ROM absence; 32-bit SRM/OS writes to 0x0C previously clobbered
 * p2p_cfg[0x0E], causing Linux to ignore PCI bus 1 (tlp0 + isp0). OSF/1 and BSD
 * walked the bridge via class code 0x060400 regardless, masking the bug.
 */
/* Shared PCI config byte-write helper lives in alpha_cia.c */

void pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt)
{
t_bool is_p2p = (pal_type != PAL_NT) && (bus == 0) && (slot == 20) && (func == 0);
t_bool is_isp = (pal_type == PAL_NT) ? ((bus == 0) && (slot == 6) && (func == 0))
                                     : ((bus == 1) && (slot == 8) && (func == 0));
t_bool is_sio = (pal_type == PAL_NT) ? ((bus == 0) && (slot == 8) && (func == 0))
                                     : ((bus == 0) && (slot == 7) && (func == 0));

sim_debug (CIA_DBG_PCI, &cia_dev, "pci_cfg_wr b=%u s=%u f=%u r=0x%02X l=%u val=0x%08X\n",
           bus, slot, func, reg, lnt, val);

if (is_p2p) {
    uint32 r = reg & 0xFF;
    if ((r == 0x10 || r == 0x14 || r == 0x38) && lnt == L_LONG &&
        (val == 0xFFFFFFFFu || val == 0xFFFFFFFEu)) {
        p2p_cfg[r] = p2p_cfg[r + 1] = p2p_cfg[r + 2] = p2p_cfg[r + 3] = 0;
        return;
        }
    alpha_pci_cfg_wr_bytes (p2p_cfg, r, val, lnt, 0x38u, 0x3Bu);
    return;
    }

if (is_isp) {
    uint32 r = reg & 0xFF;
    if (r == 0x10 && lnt == L_LONG) {
        uint32 b = (val == 0xFFFFFFFFu || val == 0xFFFFFFFEu)? 0xFFFFFF01u: ((val & ~0xFFu) | 1u);
        isp_cfg[0x10] = (uint8) (b & M8);
        isp_cfg[0x11] = (uint8) ((b >> 8) & M8);
        isp_cfg[0x12] = (uint8) ((b >> 16) & M8);
        isp_cfg[0x13] = (uint8) ((b >> 24) & M8);
        return;
        }
    if (r == 0x14 && lnt == L_LONG) {
        uint32 b = (val == 0xFFFFFFFFu)? 0xFFFFF000u: (val & ~0xFFFu);
        isp_cfg[0x14] = (uint8) (b & M8);
        isp_cfg[0x15] = (uint8) ((b >> 8) & M8);
        isp_cfg[0x16] = (uint8) ((b >> 16) & M8);
        isp_cfg[0x17] = (uint8) ((b >> 24) & M8);
        return;
        }
    if (((r >= 0x18 && r <= 0x24) || r == 0x30) && lnt == L_LONG) {
        isp_cfg[r] = isp_cfg[r + 1] = isp_cfg[r + 2] = isp_cfg[r + 3] = 0;
        return;
        }
    alpha_pci_cfg_wr_bytes (isp_cfg, r, val, lnt, 0x30u, 0x33u);
    /* OS QUIRK (Linux miata_fixup): overwrites PCI Interrupt Line (0x3C) during enumeration; re-evaluate IRQ routing immediately. */
    if (r == 0x3Cu) isp_eval_irq ();
    return;
    }

if (is_sio) {
    uint32 r = reg & 0xFF;
    /* 82378ZB PCI-ISA bridge implements no BARs or Expansion ROM (0x10..0x3B RO=0) */
    alpha_pci_cfg_wr_bytes (sio_cfg, r, val, lnt, 0x10u, 0x3Bu);
    return;
    }

if (bus == 0 && slot == 11 && func == 0 && alpha_mser_is_enabled ()) {
    alpha_mser_cfg_wr (reg, val, lnt);
    return;
    }
{
    t_bool tu_hit = FALSE;
    tu_pci_cfg_wr (bus, slot, func, reg, val, lnt, &tu_hit);
    if (tu_hit) return;
    tu_hit = FALSE;
    kz_pci_cfg_wr (bus, slot, func, reg, val, lnt, &tu_hit);
    if (tu_hit) return;
    tu_hit = FALSE;
    ide_pci_cfg_wr (bus, slot, func, reg, val, lnt, &tu_hit);
    if (tu_hit) return;
    tu_hit = FALSE;
    vga_pci_cfg_wr (bus, slot, func, reg, val, lnt, &tu_hit);
    if (tu_hit) return;
}

{
uint32 cfg_addr = ((bus & 0xFF) << 16) | ((slot & 0x1F) << 11) |
                  ((func & 0x7) << 8) | (reg & 0xFF);
cia_record_master_abort (cfg_addr);
}
}

/* PCI / ISA I/O Port Bus Dispatcher */

uint32 pci_io_rd (uint32 port, uint32 lnt)
{
uint32 p = port & 0xFFFF;
uint32 v = M32;

if ((p >= 0x0020) && (p <= 0x0021))
    v = pic_rd (&pic_master, p & 1);
else if ((p >= 0x00A0) && (p <= 0x00A1))
    v = pic_rd (&pic_slave, p & 1);
else if ((p >= 0x04D0) && (p <= 0x04D1))
    v = pic_elcr[p & 1];
else if ((p >= 0x0040) && (p <= 0x0043))
    v = pit_rd (p);
else if (p == 0x0061) {
    /* Toggle refresh bit <4> on read; reflect Timer 2 out on bit <5> */
    port_b_61 ^= 0x10;
    if (port_b_61 & 1) {
        ALPHA_PIT_CH *c2 = &miata_pit.ch[2];
        uint16 rld = c2->reload ? c2->reload : 0xFFFFu;
        if (c2->mode == 2 || c2->mode == 3) {
            if (c2->count > 16u) c2->count -= 16u;
            else c2->count = rld;
            if (c2->mode == 3)
                c2->out = (c2->count > (rld >> 1)) ? 1 : 0;
            else
                c2->out = (c2->count <= 16u) ? 0 : 1;
            }
        else {
            if (c2->count > 16u) {
                c2->count -= 16u;
                c2->out = 0;
                }
            else {
                c2->count = 0;
                c2->out = 1;
                }
            }
        }
    if (miata_pit.ch[2].out) port_b_61 |= 0x20;
    else port_b_61 &= ~0x20;
    v = port_b_61;
    }
else if (p >= 0x0804 && p <= 0x0806)
    v = (uint8) ((eb164_pld_pending () >> ((p - 0x0804u) * 8u)) & 0xFFu);
else if ((p >= 0x0070) && (p <= 0x0073))
    v = rtc_rd (p);
else if ((p >= 0x03F8) && (p <= 0x03FF))
    v = uart_rd (0, p & 7);
else if ((p >= 0x02F8) && (p <= 0x02FF))
    v = uart_rd (1, p & 7);
else if ((p >= 0x0378) && (p <= 0x037A)) {
    if (p == 0x0378) v = lpt_data;
    else if (p == 0x0379) v = lpt_stat;
    else v = lpt_ctrl;
    }
else if (((p == 0x03F0 || p == 0x03F1) && superio_unlocked == 2) ||
         (p == 0x0370 || p == 0x0371)) {
    if ((p & 1) == 0) v = superio_idx;
    else if (superio_idx < 0x30u) v = superio_global[superio_idx];
    else v = (superio_ldn < 10u)? superio_dev_regs[superio_ldn][superio_idx]: 0;
    }
else if (p == 0x0080)
    v = 0;
else if ((isp_cfg[0x04] & 1) && ((p & ~0xFFu) == (isp_bar0 () & 0xFF00u)))
    v = isp_reg_rd (p & 0xFFu, lnt);
else {
    t_bool hit = FALSE;
    uint32 tv = tu_pci_io_rd (p, lnt, &hit);
    if (!hit) tv = kz_pci_io_rd (p, lnt, &hit);
    if (!hit) tv = fdc_io_rd (p, lnt, &hit);
    if (!hit) tv = dma8237_io_rd (p, lnt, &hit);
    if (!hit) tv = ide_pci_io_rd (p, lnt, &hit);
    if (!hit) tv = sb_io_rd (p, lnt, &hit);
    if (!hit && digi_io_is_port (p)) { tv = digi_io_rd (p); hit = TRUE; }
    if (!hit) tv = kbd_io_rd (p, lnt, &hit);
    if (!hit) tv = vga_pci_io_rd (p, lnt, &hit);
    if (!hit) tv = alpha_mser_io_rd (p, lnt, &hit);
    if (hit) v = tv;
    }

if (!((p >= 0x20u && p <= 0x21u) || (p >= 0x70u && p <= 0x73u) ||
      (p >= 0xA0u && p <= 0xA1u) || (p >= 0x3F8u && p <= 0x3FFu) ||
      (p >= 0x8400u && p <= 0x84FFu)))
    sim_debug (CIA_DBG_IO, &cia_dev, "pci_io_rd port=0x%04X l=%u -> 0x%X\n", p, lnt, v);

switch (lnt) {
    case L_BYTE: return v & M8;
    case L_WORD: return v & M16;
    default:     return v & M32;
    }
}

void pci_io_wr (uint32 port, uint32 val, uint32 lnt)
{
uint32 p = port & 0xFFFF;
uint8 b = (uint8) (val & M8);

if ((p >= 0x0020) && (p <= 0x0021))
    pic_wr (&pic_master, p & 1, b);
else if ((p >= 0x00A0) && (p <= 0x00A1))
    pic_wr (&pic_slave, p & 1, b);
else if ((p >= 0x04D0) && (p <= 0x04D1))
    pic_elcr[p & 1] = b;
else if ((p >= 0x0040) && (p <= 0x0043))
    pit_wr (p, b);
else if (p == 0x0061) {
    uint8 prev_gate = port_b_61 & 1;
    sim_debug (CIA_DBG_IO, &cia_dev, "wr port 0x61 <- 0x%02X (mode=%u cnt=%u)\n", b, miata_pit.ch[2].mode, miata_pit.ch[2].count);
    port_b_61 = (port_b_61 & 0x30) | (b & 0x0F);
    if (!prev_gate && (b & 1)) {
        miata_pit.ch[2].count = miata_pit.ch[2].reload ? miata_pit.ch[2].reload : 0xFFFFu;
        miata_pit.ch[2].out = (miata_pit.ch[2].mode == 0 || miata_pit.ch[2].mode == 1) ? 0 : 1;
        }
    }
else if (p >= 0x0804 && p <= 0x0806) {
    eb164_irq_mask[p - 0x0804u] = b;
    sim_debug (CIA_DBG_IO, &cia_dev, "wr eb164_irq_mask[0x%03X] <- 0x%02X\n", p, b);
    if (pal_type == PAL_NT)
        pyxis_eval_irq ();
    }
else if ((p >= 0x0070) && (p <= 0x0073))
    rtc_wr (p, b);
else if ((p >= 0x03F8) && (p <= 0x03FF))
    uart_wr (0, p & 7, b);
else if ((p >= 0x02F8) && (p <= 0x02FF))
    uart_wr (1, p & 7, b);
else if ((p >= 0x0378) && (p <= 0x037A)) {
    if (p == 0x0378) lpt_data = b;
    else if (p == 0x037A) lpt_ctrl = b & 0x3Fu;
    }
else if (p == 0x03F0 && superio_unlocked < 2 && b == 0x55) {
    superio_unlocked++;
    }
else if (((p == 0x03F0 || p == 0x03F1) && superio_unlocked == 2) ||
         (p == 0x0370 || p == 0x0371)) {
    if ((p & 1) == 0) {
        if (b == 0xAA) superio_unlocked = 0;
        else superio_idx = b;
        }
    else {
        if (superio_idx == 0x07u) superio_ldn = (b < 10u)? b: 0;
        else if (superio_idx < 0x30u) superio_global[superio_idx] = b;
        else if (superio_ldn < 10u) superio_dev_regs[superio_ldn][superio_idx] = b;
        }
    }
else if ((isp_cfg[0x04] & 1) && ((p & ~0xFFu) == (isp_bar0 () & 0xFF00u)))
    isp_reg_wr (p & 0xFFu, val, lnt);
else {
    t_bool hit = FALSE;
    tu_pci_io_wr (p, val, lnt, &hit);
    if (!hit) kz_pci_io_wr (p, val, lnt, &hit);
    if (!hit) fdc_io_wr (p, val, lnt, &hit);
    if (!hit) dma8237_io_wr (p, val, lnt, &hit);
    if (!hit) ide_pci_io_wr (p, val, lnt, &hit);
    if (!hit) sb_io_wr (p, val, lnt, &hit);
    if (!hit && digi_io_is_port (p)) { digi_io_wr (p, val); hit = TRUE; }
    if (!hit) kbd_io_wr (p, val, lnt, &hit);
    if (!hit) vga_pci_io_wr (p, val, lnt, &hit);
    if (!hit) alpha_mser_io_wr (p, val, lnt, &hit);
    }
if (!((p >= 0x20u && p <= 0x21u) || (p >= 0x70u && p <= 0x73u) ||
      (p >= 0xA0u && p <= 0xA1u) || (p >= 0x3F8u && p <= 0x3FFu) ||
      (p >= 0x8400u && p <= 0x84FFu)))
    sim_debug (CIA_DBG_IO, &cia_dev, "pci_io_wr port=0x%04X l=%u <- 0x%X\n", p, lnt, val);
return;
}

/* PCI Memory Space Bus Dispatcher */

uint32 pci_mem_rd (uint32 addr, uint32 lnt)
{
if (pal_type == PAL_NT && addr >= EB164_NVRAM_BASE && addr < (EB164_NVRAM_BASE + 0x10000u)) {
    uint32 off = addr - EB164_NVRAM_BASE;
    uint32 v = eb164_flash_rd (off);
    if (lnt >= L_WORD) v |= ((uint32) eb164_flash_rd (off + 1u)) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) eb164_flash_rd (off + 2u)) << 16;
        v |= ((uint32) eb164_flash_rd (off + 3u)) << 24;
        }
    return v;
    }
if (digi_mem_is_addr (addr)) {
    uint32 v = digi_mem_rd_byte (addr);
    if (lnt >= L_WORD) v |= ((uint32) digi_mem_rd_byte (addr + 1u)) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) digi_mem_rd_byte (addr + 2u)) << 16;
        v |= ((uint32) digi_mem_rd_byte (addr + 3u)) << 24;
        }
    return v;
    }
if ((isp_cfg[0x04] & 2) && ((addr & ~0xFFFu) == (isp_bar1 () & ~0xFFFu)))
    return isp_reg_rd (addr & 0xFFu, lnt);
{
    t_bool hit = FALSE;
    uint32 tv = tu_pci_mem_rd (addr, lnt, &hit);
    if (hit) return tv;
    tv = kz_pci_mem_rd (addr, lnt, &hit);
    if (hit) return tv;
    tv = vga_pci_mem_rd (addr, lnt, &hit);
    if (hit) return tv;
}
switch (lnt) {
    case L_BYTE: return M8;
    case L_WORD: return M16;
    default:     return M32;
    }
}

void pci_mem_wr (uint32 addr, uint32 val, uint32 lnt)
{
if (pal_type == PAL_NT && addr >= EB164_NVRAM_BASE && addr < (EB164_NVRAM_BASE + 0x10000u)) {
    eb164_flash_wr (addr - EB164_NVRAM_BASE, (uint8) (val & 0xFFu));
    return;
    }
if (digi_mem_is_addr (addr)) {
    digi_mem_wr_byte (addr, (uint8) (val & 0xFFu));
    if (lnt >= L_WORD) digi_mem_wr_byte (addr + 1u, (uint8) ((val >> 8) & 0xFFu));
    if (lnt >= L_LONG) {
        digi_mem_wr_byte (addr + 2u, (uint8) ((val >> 16) & 0xFFu));
        digi_mem_wr_byte (addr + 3u, (uint8) ((val >> 24) & 0xFFu));
        }
    return;
    }
if ((isp_cfg[0x04] & 2) && ((addr & ~0xFFFu) == (isp_bar1 () & ~0xFFFu))) {
    isp_reg_wr (addr & 0xFFu, val, lnt);
    return;
    }
{
    t_bool hit = FALSE;
    tu_pci_mem_wr (addr, val, lnt, &hit);
    if (hit) return;
    kz_pci_mem_wr (addr, val, lnt, &hit);
    if (hit) return;
    vga_pci_mem_wr (addr, val, lnt, &hit);
    if (hit) return;
}
return;
}

/* CIA PCI DMA Window Address Translation (Direct & Scatter-Gather) */

t_bool cia_dma_trans (uint32 pci_addr, t_uint64 *phys_addr)
{
uint32 w;

for (w = 0; w < 4; w++) {
    uint32 wbase = cia_wbase[w];
    uint32 wmask = cia_wmask[w] & CIA_WMASK_ADDR_MASK;
    uint32 base_match, addr_match;

    if (!(wbase & CIA_WBASE_W_EN)) continue;
    base_match = (wbase & CIA_WBASE_ADDR_MASK) & ~wmask;
    addr_match = (pci_addr & CIA_WBASE_ADDR_MASK) & ~wmask;
    if (addr_match != base_match) continue;

    if (wbase & CIA_WBASE_SG_EN) {
        /* Scatter-Gather translation: 8KB pages, 64-bit SG PTE in RAM */
        t_uint64 sg_base = ((t_uint64) (cia_tbase[w] & 0xFFFFFF00u)) << 2;
        uint32 offset_in_win = pci_addr & (wmask | 0x000FFFFFu);
        uint32 vpn = offset_in_win >> 13;
        t_uint64 pte_pa = (sg_base + (((t_uint64) vpn) << 3)) & PA_MASK;
        t_uint64 sg_pte;

        if (!ADDR_IS_MEM (pte_pa)) {
            cia_err = cia_err | CIA_ERR_PA_PTE_INV | CIA_ERR_VALID;
            return FALSE;
            }
        sg_pte = M[pte_pa >> 3];
        if (!(sg_pte & 1)) {
            cia_err = cia_err | CIA_ERR_PA_PTE_INV | CIA_ERR_VALID;
            return FALSE;
            }
        *phys_addr = (((sg_pte >> 1) & 0x7FFFFFFFull) << 13) | (pci_addr & 0x1FFFu);
        return TRUE;
        }
    else {
        /* Direct-mapped DMA window: T_BASE<31:18> << 2 supplies PA<33:20> [CIAHRM] */
        t_uint64 tbase_pa = ((t_uint64) (cia_tbase[w] & 0xFFFC0000u)) << 2;
        t_uint64 win_off = pci_addr & (wmask | 0x000FFFFFu);
        *phys_addr = (tbase_pa | win_off) & PA_MASK;
        return TRUE;
        }
    }
return FALSE;
}

/* Page-chunked 8 KB PCI DMA read/write (shared alpha_cia.c) */
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len)
{
return alpha_dma_rd_pages (cia_dma_trans, pci_addr, buf, len, NULL, 0);
}

t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len)
{
return alpha_dma_wr_pages (cia_dma_trans, pci_addr, buf, len, NULL, 0);
}

/* Decode Alpha Sparse Length Code (<4:3>) to SIMH L_BYTE/L_WORD/L_LONG */

static uint32 cia_sparse_lnt (t_uint64 pa)
{
uint32 sc = ((uint32) (pa >> 3)) & 3;
if (sc == 0) return L_BYTE;
if (sc == 1) return L_WORD;
return L_LONG;
}

/* CIA / Pyxis Physical I/O Read Dispatcher */

t_bool cia_rd (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
uint32 off = ((uint32) pa) & 0xFFFF;
uint32 v32 = 0, port, slot, func, reg, bus, slnt, shift;

*val = 0;

/* 1. Sparse PCI Memory Space (0x80_0000_0000 - 0x85_7FFF_FFFF) [CIAHRM] */
if ((pa >= CIA_SPARSE_MEM0_BASE) && (pa < CIA_SPARSE_MEM2_END)) {
    uint32 maddr;
    if (pa < CIA_SPARSE_MEM0_END)
        maddr = ((uint32) ((pa >> 5) & 0x1FFFFFFFu)) | (cia_hae_mem & 0xE0000000u);
    else if (pa < CIA_SPARSE_MEM1_END)
        maddr = ((uint32) ((pa >> 5) & 0x07FFFFFFu)) | ((cia_hae_mem << 16) & 0xF8000000u);
    else
        maddr = ((uint32) ((pa >> 5) & 0x03FFFFFFu)) | ((cia_hae_mem << 24) & 0xFC000000u);
    slnt = cia_sparse_lnt (pa);
    shift = (maddr & 3) * 8;
    v32 = pci_mem_rd (maddr, slnt);
    *val = ((t_uint64) v32) << shift;
    return TRUE;
    }

/* 2. Sparse PCI/ISA I/O Space (0x85_8000_0000 - 0x85_FFFF_FFFF) [CIAHRM] */
if ((pa >= CIA_SPARSE_IO_A_BASE) && (pa < CIA_SPARSE_IO_B_END)) {
    port = (uint32) ((pa >> 5) & 0x01FFFFFFu);
    if (pa >= CIA_SPARSE_IO_A_END)
        port = port | (cia_hae_io & 0xFE000000u);
    slnt = cia_sparse_lnt (pa);
    shift = (port & 3) * 8;
    v32 = pci_io_rd (port, slnt);
    *val = (((t_uint64) v32) << shift) | (t_uint64) v32;
    return TRUE;
    }

/* 3. Dense PCI Memory Space (0x86_0000_0000 - 0x86_FFFF_FFFF) */
if ((pa >= CIA_DENSE_MEM_BASE) && (pa < CIA_DENSE_MEM_END)) {
    uint32 paddr = (uint32) (pa & M32);
    if (lnt == L_QUAD) {
        t_uint64 lo = (t_uint64) pci_mem_rd (paddr, L_LONG);
        t_uint64 hi = (t_uint64) pci_mem_rd (paddr + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else {
        *val = pci_mem_rd (paddr, lnt);
        }
    return TRUE;
    }

/* 4. Sparse PCI Configuration Space (0x87_0000_0000 - 0x87_1FFF_FFFF) */
if ((pa >= CIA_SPARSE_CFG_BASE) && (pa < CIA_SPARSE_CFG_END)) {
    slnt = cia_sparse_lnt (pa);
    reg = (uint32) ((pa >> 5) & 0xFF);
    func = (uint32) ((pa >> 13) & 0x7);
    slot = (uint32) ((pa >> 16) & 0x1F);
    bus = ((cia_cfg & 3) != 0)? ((uint32) ((pa >> 21) & 0xFF)): 0;
    shift = (reg & 3) * 8;
    v32 = pci_cfg_rd (bus, slot, func, reg, slnt);
    *val = ((t_uint64) v32) << shift;
    sim_debug (CIA_DBG_PCI, &cia_dev, "sparse_cfg_rd pa=0x%010llX cfg=%u b=%u s=%u f=%u r=0x%02X -> 0x%08X\n",
               (unsigned long long) pa, cia_cfg, bus, slot, func, reg, v32);
    return TRUE;
    }

/* 5. PCI IACK Space (0x87_2000_0000 - 0x87_3FFF_FFFF) */
if ((pa >= CIA_PCI_IACK_BASE) && (pa < CIA_PCI_IACK_END)) {
    *val = pic_iack ();
    return TRUE;
    }

/* 6. CIA General & Error CSRs (0x87_4000_0000 - 0x87_4FFF_FFFF) */
if ((pa >= CIA_CSR_BASE) && (pa < CIA_CSR_END)) {
    switch (off & 0xFFC0) {
        case CIA_CSR_REV:        *val = (pal_type == PAL_NT) ? 0x00000002u : cia_rev; break;
        case CIA_CSR_PCI_LAT:    *val = cia_pci_lat; break;
        case CIA_CSR_CTRL:       *val = cia_ctrl; break;
        case CIA_CSR_CNFG:       *val = cia_cnfg; break;
        case CIA_CSR_HAE_MEM:    *val = cia_hae_mem; break;
        case CIA_CSR_HAE_IO:     *val = cia_hae_io; break;
        case CIA_CSR_CFG:        *val = cia_cfg; break;
        case CIA_CSR_CACK_EN:    *val = cia_cack_en; break;
        case CIA_CSR_DIAG:       *val = cia_diag; break;
        case CIA_CSR_DIAG_CHECK: *val = cia_diag_check; break;
        case CIA_CSR_PERF_MON:   *val = cia_perf_mon; break;
        case CIA_CSR_PERF_CTL:   *val = cia_perf_ctl; break;
        case CIA_CSR_CPU_ERR0:   *val = cia_cpu_err0; break;
        case CIA_CSR_CPU_ERR1:   *val = cia_cpu_err1; break;
        case CIA_CSR_ERR:        *val = cia_err; break;
        case CIA_CSR_STAT:       *val = cia_stat; break;
        case CIA_CSR_ERR_MASK:   *val = cia_err_mask; break;
        case CIA_CSR_SYN:        *val = cia_syn; break;
        case CIA_CSR_MEM_ERR0:   *val = cia_mem_err0; break;
        case CIA_CSR_MEM_ERR1:   *val = cia_mem_err1; break;
        case CIA_CSR_PCI_ERR0:   *val = cia_pci_err0; break;
        case CIA_CSR_PCI_ERR1:   *val = cia_pci_err1; break;
        case CIA_CSR_PCI_ERR2:   *val = cia_pci_err2; break;
        default:                 *val = 0; break;
        }
    sim_debug (CIA_DBG_PCI, &cia_dev, "cia_csr_rd off=0x%04X -> 0x%llX\n",
               off & 0xFFC0u, (unsigned long long) *val);
    return TRUE;
    }

/* 7. CIA Memory Controller CSRs (0x87_5000_0000 - 0x87_5FFF_FFFF) */
if ((pa >= CIA_MCR_BASE) && (pa < CIA_MCR_END)) {
    uint32 moff = off & 0xFFC0;
    if (moff == CIA_MCR_MCR) *val = cia_mcr;
    else if ((moff >= 0x0600) && (moff <= 0x0980)) {
        uint32 idx = (moff - 0x0600) >> 7;
        if ((idx == 0) && (cia_mba[0] == 0))
            cia_mba[0] = cia_calc_mba0 (MEMSIZE);
        *val = cia_mba[idx & 7];
        }
    else if ((moff >= 0x0A00) && (moff <= 0x0B80))
        *val = cia_mbm[((moff - 0x0A00) >> 7) & 3];
    return TRUE;
    }

/* 8. CIA PCI DMA Windows & SG TLB (0x87_6000_0000 - 0x87_6FFF_FFFF) */
if ((pa >= CIA_WIN_BASE) && (pa < CIA_WIN_END)) {
    switch (off & 0xFFC0) {
        case CIA_WIN_W0_BASE: *val = cia_wbase[0]; break;
        case CIA_WIN_W0_MASK: *val = cia_wmask[0]; break;
        case CIA_WIN_T0_BASE: *val = cia_tbase[0]; break;
        case CIA_WIN_W1_BASE: *val = cia_wbase[1]; break;
        case CIA_WIN_W1_MASK: *val = cia_wmask[1]; break;
        case CIA_WIN_T1_BASE: *val = cia_tbase[1]; break;
        case CIA_WIN_W2_BASE: *val = cia_wbase[2]; break;
        case CIA_WIN_W2_MASK: *val = cia_wmask[2]; break;
        case CIA_WIN_T2_BASE: *val = cia_tbase[2]; break;
        case CIA_WIN_W3_BASE: *val = cia_wbase[3]; break;
        case CIA_WIN_W3_MASK: *val = cia_wmask[3]; break;
        case CIA_WIN_T3_BASE: *val = cia_tbase[3]; break;
        case CIA_WIN_W_DAC:   *val = cia_wdac; break;
        default:              *val = 0; break;
        }
    sim_debug (CIA_DBG_PCI, &cia_dev, "cia_win_rd off=0x%04X -> 0x%llX\n",
               off & 0xFFC0u, (unsigned long long) *val);
    return TRUE;
    }

/* 9. Tigbus / Flash ROM Window (0x87_8000_0000 - 0x87_9FFF_FFFF) */
if ((pa >= CIA_FLASH_BASE) && (pa < CIA_FLASH_END))
    return rom_rd (ROMBASE + (pa & (ROMSIZE - 1)), val, lnt);

/* 10. Pyxis Interrupt Controller CSRs (0x87_A000_0000 - 0x87_AFFF_FFFF) */
if ((pa >= PYXIS_INT_BASE) && (pa < PYXIS_INT_END)) {
    switch (off & 0xFFC0) {
        case PYXIS_INT_REQ:   *val = pyxis_int_req; break;
        case PYXIS_INT_MASK:  *val = pyxis_int_mask; break;
        case PYXIS_INT_HILO:  *val = pyxis_int_hilo; break;
        case PYXIS_INT_ROUTE: *val = pyxis_int_route; break;
        case PYXIS_GPO:       *val = pyxis_gpo; break;
        case PYXIS_INT_CNFG:  *val = pyxis_int_cnfg; break;
        case PYXIS_RT_COUNT:  *val = pyxis_rt_count++; break;
        case PYXIS_INT_TIME:  *val = pyxis_int_time; break;
        case PYXIS_IIC_CTRL:  *val = pyxis_iic_ctrl; break;
        default:              *val = 0; break;
        }
    sim_debug (CIA_DBG_PCI, &cia_dev, "cia_win_rd off=0x%04X -> 0x%llX\n",
               off & 0xFFC0u, (unsigned long long) *val);
    return TRUE;
    }

/* 11. EV56 BWX Linear PCI Spaces (0x88_0000_0000 - 0x8B_FFFF_FFFF) */
if ((pa >= CIA_BWX_MEM_BASE) && (pa < CIA_BWX_MEM_END)) {
    uint32 paddr = (uint32) (pa & M32);
    if (lnt == L_QUAD) {
        t_uint64 lo = (t_uint64) pci_mem_rd (paddr, L_LONG);
        t_uint64 hi = (t_uint64) pci_mem_rd (paddr + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else {
        *val = pci_mem_rd (paddr, lnt);
        }
    return TRUE;
    }
if ((pa >= CIA_BWX_IO_BASE) && (pa < CIA_BWX_IO_END)) {
    *val = pci_io_rd ((uint32) (pa & M32), lnt);
    return TRUE;
    }
if ((pa >= CIA_BWX_CFG0_BASE) && (pa < CIA_BWX_CFG0_END)) {
    reg = (uint32) (pa & 0xFF);
    func = (uint32) ((pa >> 8) & 0x7);
    slot = (uint32) ((pa >> 11) & 0x1F);
    *val = pci_cfg_rd (0, slot, func, reg, lnt);
    return TRUE;
    }
if ((pa >= CIA_BWX_CFG1_BASE) && (pa < CIA_BWX_CFG1_END)) {
    reg = (uint32) (pa & 0xFF);
    func = (uint32) ((pa >> 8) & 0x7);
    slot = (uint32) ((pa >> 11) & 0x1F);
    bus = (uint32) ((pa >> 16) & 0xFF);
    *val = pci_cfg_rd (bus, slot, func, reg, lnt);
    return TRUE;
    }

return TRUE;
}

/* CIA / Pyxis Physical I/O Write Dispatcher */

t_bool cia_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
uint32 off = ((uint32) pa) & 0xFFFF;
uint32 v32 = (uint32) (val & M32), port, slot, func, reg, bus, slnt, shift;

/* 1. Sparse PCI Memory Space (0x80_0000_0000 - 0x85_7FFF_FFFF) [CIAHRM] */
if ((pa >= CIA_SPARSE_MEM0_BASE) && (pa < CIA_SPARSE_MEM2_END)) {
    uint32 maddr;
    if (pa < CIA_SPARSE_MEM0_END)
        maddr = ((uint32) ((pa >> 5) & 0x1FFFFFFFu)) | (cia_hae_mem & 0xE0000000u);
    else if (pa < CIA_SPARSE_MEM1_END)
        maddr = ((uint32) ((pa >> 5) & 0x07FFFFFFu)) | ((cia_hae_mem << 16) & 0xF8000000u);
    else
        maddr = ((uint32) ((pa >> 5) & 0x03FFFFFFu)) | ((cia_hae_mem << 24) & 0xFC000000u);
    slnt = cia_sparse_lnt (pa);
    shift = (maddr & 3) * 8;
    v32 = (uint32) ((val >> shift) & M32);
    pci_mem_wr (maddr, v32, slnt);
    return TRUE;
    }

/* 2. Sparse PCI/ISA I/O Space (0x85_8000_0000 - 0x85_FFFF_FFFF) [CIAHRM] */
if ((pa >= CIA_SPARSE_IO_A_BASE) && (pa < CIA_SPARSE_IO_B_END)) {
    port = (uint32) ((pa >> 5) & 0x01FFFFFFu);
    if (pa >= CIA_SPARSE_IO_A_END)
        port = port | (cia_hae_io & 0xFE000000u);
    slnt = cia_sparse_lnt (pa);
    shift = (port & 3) * 8;
    v32 = (uint32) ((val >> shift) & M32);
    pci_io_wr (port, v32, slnt);
    return TRUE;
    }

/* 3. Dense PCI Memory Space */
if ((pa >= CIA_DENSE_MEM_BASE) && (pa < CIA_DENSE_MEM_END)) {
    uint32 paddr = (uint32) (pa & M32);
    if (lnt == L_QUAD) {
        pci_mem_wr (paddr, (uint32) (val & M32), L_LONG);
        pci_mem_wr (paddr + 4u, (uint32) ((val >> 32) & M32), L_LONG);
        }
    else {
        pci_mem_wr (paddr, v32, lnt);
        }
    return TRUE;
    }

/* 4. Sparse PCI Configuration Space */
if ((pa >= CIA_SPARSE_CFG_BASE) && (pa < CIA_SPARSE_CFG_END)) {
    slnt = cia_sparse_lnt (pa);
    reg = (uint32) ((pa >> 5) & 0xFF);
    func = (uint32) ((pa >> 13) & 0x7);
    slot = (uint32) ((pa >> 16) & 0x1F);
    bus = ((cia_cfg & 3) != 0)? ((uint32) ((pa >> 21) & 0xFF)): 0;
    shift = (reg & 3) * 8;
    sim_debug (CIA_DBG_PCI, &cia_dev, "sparse_cfg_wr pa=0x%010llX cfg=%u b=%u s=%u f=%u r=0x%02X val=0x%08X\n",
               (unsigned long long) pa, cia_cfg, bus, slot, func, reg, v32);
    pci_cfg_wr (bus, slot, func, reg, (uint32) ((val >> shift) & M32), slnt);
    return TRUE;
    }

/* 5. CIA General & Error CSRs */
if ((pa >= CIA_CSR_BASE) && (pa < CIA_CSR_END)) {
    sim_debug (CIA_DBG_PCI, &cia_dev, "cia_csr_wr off=0x%04X <- 0x%08X\n", off & 0xFFC0u, v32);
    switch (off & 0xFFC0) {
        case CIA_CSR_PCI_LAT:    cia_pci_lat = v32; break;
        case CIA_CSR_CTRL:       cia_ctrl = v32; break;
        case CIA_CSR_CNFG:       cia_cnfg = v32; break;
        case CIA_CSR_HAE_MEM:    cia_hae_mem = v32; break;
        case CIA_CSR_HAE_IO:     cia_hae_io = v32; break;
        case CIA_CSR_CFG:        cia_cfg = v32 & 3; break;
        case CIA_CSR_CACK_EN:    cia_cack_en = v32; break;
        case CIA_CSR_DIAG:       cia_diag = v32; break;
        case CIA_CSR_DIAG_CHECK: cia_diag_check = v32; break;
        case CIA_CSR_PERF_MON:   cia_perf_mon = v32; break;
        case CIA_CSR_PERF_CTL:   cia_perf_ctl = v32; break;
        case CIA_CSR_ERR:
            cia_err = cia_err & ~v32;
            if ((cia_err & ~CIA_ERR_VALID) == 0) cia_err = 0;
            if ((cia_err & cia_err_mask) == 0) {
                ev5_mchk = 0;
                pyxis_set_irq (0u, FALSE);
                }
            break;
        case CIA_CSR_STAT:       cia_stat = cia_stat & ~v32; break;
        case CIA_CSR_ERR_MASK:
            cia_err_mask = v32;
            if ((cia_err & cia_err_mask) == 0) {
                ev5_mchk = 0;
                pyxis_set_irq (0u, FALSE);
                }
            break;
        case CIA_CSR_SYN:        cia_syn = v32; break;
        default:                 break;
        }
    return TRUE;
    }

/* 6. CIA Memory Controller CSRs */
if ((pa >= CIA_MCR_BASE) && (pa < CIA_MCR_END)) {
    uint32 moff = off & 0xFFC0;
    if (moff == CIA_MCR_MCR) cia_mcr = v32;
    else if ((moff >= 0x0600) && (moff <= 0x0980))
        cia_mba[((moff - 0x0600) >> 7) & 7] = v32;
    else if ((moff >= 0x0A00) && (moff <= 0x0B80))
        cia_mbm[((moff - 0x0A00) >> 7) & 3] = v32;
    return TRUE;
    }

/* 7. CIA PCI DMA Windows & SG TLB */
if ((pa >= CIA_WIN_BASE) && (pa < CIA_WIN_END)) {
    sim_debug (CIA_DBG_PCI, &cia_dev, "cia_win_wr off=0x%04X <- 0x%08X\n", off & 0xFFC0u, v32);
    switch (off & 0xFFC0) {
        case CIA_WIN_TBIA:    break;          /* INTENTIONAL QUIRK: CIA_BROKEN_TBIA_SIZE erratum; OSes use dummy-page/arena invalidation */
        case CIA_WIN_W0_BASE: cia_wbase[0] = v32; break;
        case CIA_WIN_W0_MASK: cia_wmask[0] = v32; break;
        case CIA_WIN_T0_BASE: cia_tbase[0] = v32; break;
        case CIA_WIN_W1_BASE: cia_wbase[1] = v32; break;
        case CIA_WIN_W1_MASK: cia_wmask[1] = v32; break;
        case CIA_WIN_T1_BASE: cia_tbase[1] = v32; break;
        case CIA_WIN_W2_BASE: cia_wbase[2] = v32; break;
        case CIA_WIN_W2_MASK: cia_wmask[2] = v32; break;
        case CIA_WIN_T2_BASE: cia_tbase[2] = v32; break;
        case CIA_WIN_W3_BASE: cia_wbase[3] = v32; break;
        case CIA_WIN_W3_MASK: cia_wmask[3] = v32; break;
        case CIA_WIN_T3_BASE: cia_tbase[3] = v32; break;
        case CIA_WIN_W_DAC:   cia_wdac = v32; break;
        default:              break;
        }
    return TRUE;
    }

/* 8. Tigbus / Flash ROM Window */
if ((pa >= CIA_FLASH_BASE) && (pa < CIA_FLASH_END))
    return rom_wr (ROMBASE + (pa & (ROMSIZE - 1)), val, lnt);

/* 9. Pyxis Interrupt Controller CSRs */
if ((pa >= PYXIS_INT_BASE) && (pa < PYXIS_INT_END)) {
    switch (off & 0xFFC0) {
        case PYXIS_INT_REQ:
            /* Level-sensitive lines still driven active cannot be cleared by W1C */
            pyxis_int_req = (pyxis_int_req & ~val) | pyxis_int_level;
            sim_debug (CIA_DBG_IRQ, &cia_dev,
                       "wr PYXIS_INT_REQ w1c=0x%016llX lvl=0x%016llX -> 0x%016llX\n",
                       (unsigned long long) val, (unsigned long long) pyxis_int_level,
                       (unsigned long long) pyxis_int_req);
            pyxis_eval_irq ();
            break;
        case PYXIS_INT_MASK:
            sim_debug (CIA_DBG_IRQ, &cia_dev,
                       "wr PYXIS_INT_MASK=0x%016llX (was 0x%016llX req=0x%016llX)\n",
                       (unsigned long long) val, (unsigned long long) pyxis_int_mask,
                       (unsigned long long) pyxis_int_req);
            pyxis_int_mask = val;
            pyxis_eval_irq ();
            break;
        case PYXIS_INT_HILO:  /* INTENTIONAL QUIRK: OSes preserve SRM handoff polarity across MX5/MiataGL */
            sim_debug (CIA_DBG_IRQ, &cia_dev, "wr PYXIS_INT_HILO=0x%016llX\n",
                       (unsigned long long) val);
            pyxis_int_hilo = val;
            break;
        case PYXIS_INT_ROUTE:
            sim_debug (CIA_DBG_IRQ, &cia_dev, "wr PYXIS_INT_ROUTE=0x%016llX\n",
                       (unsigned long long) val);
            pyxis_int_route = val;
            break;
        case PYXIS_GPO:       pyxis_gpo = val; break;
        case PYXIS_INT_CNFG:  pyxis_int_cnfg = v32; break;
        case PYXIS_RT_COUNT:  pyxis_rt_count = val; break; /* INTENTIONAL QUIRK: OSes preserve SRM handoff RT_COUNT */
        case PYXIS_INT_TIME:  pyxis_int_time = v32; break;
        case PYXIS_IIC_CTRL:  pyxis_iic_ctrl = v32; break;
        default:              break;
        }
    return TRUE;
    }

/* 10. EV56 BWX Linear PCI Spaces */
if ((pa >= CIA_BWX_MEM_BASE) && (pa < CIA_BWX_MEM_END)) {
    uint32 paddr = (uint32) (pa & M32);
    if (lnt == L_QUAD) {
        pci_mem_wr (paddr, (uint32) (val & M32), L_LONG);
        pci_mem_wr (paddr + 4u, (uint32) ((val >> 32) & M32), L_LONG);
        }
    else {
        pci_mem_wr (paddr, v32, lnt);
        }
    return TRUE;
    }
if ((pa >= CIA_BWX_IO_BASE) && (pa < CIA_BWX_IO_END)) {
    pci_io_wr ((uint32) (pa & M32), v32, lnt);
    return TRUE;
    }
if ((pa >= CIA_BWX_CFG0_BASE) && (pa < CIA_BWX_CFG0_END)) {
    reg = (uint32) (pa & 0xFF);
    func = (uint32) ((pa >> 8) & 0x7);
    slot = (uint32) ((pa >> 11) & 0x1F);
    pci_cfg_wr (0, slot, func, reg, v32, lnt);
    return TRUE;
    }
if ((pa >= CIA_BWX_CFG1_BASE) && (pa < CIA_BWX_CFG1_END)) {
    reg = (uint32) (pa & 0xFF);
    func = (uint32) ((pa >> 8) & 0x7);
    slot = (uint32) ((pa >> 11) & 0x1F);
    bus = (uint32) ((pa >> 16) & 0xFF);
    pci_cfg_wr (bus, slot, func, reg, v32, lnt);
    return TRUE;
    }

return TRUE;
}

/* CIA / Pyxis Reset */

/* Place MSER at 0x8C00/0x8C20 IRQ 9 (EB164 PLD bit 8 / Pyxis bit 16 under
   PAL_NT; Pyxis bit 17 under SRM) to avoid colliding with ARC Tulip (0x8800,
   IRQ 8), ISP1020 (0x8400, IRQ 16), and VGA (IRQ 17). */
static uint32 miata_mser_asserted = 64u;
static void miata_mser_irq_cb (t_bool asserted)
{
uint8 cfg3c = (uint8) (alpha_mser_cfg_rd (0x3Cu, L_BYTE) & 0xFFu);
pyxis_set_pci_irq (cfg3c, 16u, &miata_mser_asserted, asserted);
}

t_stat cia_reset (DEVICE *dptr)
{
uint32 i;
alpha_mser_set_irq_cb (miata_mser_irq_cb);
alpha_mser_init_pci (0x8C00u, 0x8C20u, 9u);
miata_mser_asserted = 64u;

cia_pci_lat = 0;
cia_ctrl = 0;
cia_cnfg = 0;
cia_hae_mem = 0;
cia_hae_io = 0;
cia_cfg = 0;
cia_cack_en = 0;
cia_diag = 0;
cia_diag_check = 0;
cia_perf_mon = 0;
cia_perf_ctl = 0;
cia_cpu_err0 = 0;
cia_cpu_err1 = 0;
cia_err = 0;
cia_stat = 0;
cia_err_mask = 0;
cia_syn = 0;
cia_mem_err0 = 0;
cia_mem_err1 = 0;
cia_pci_err0 = 0;
cia_pci_err1 = 0;
cia_pci_err2 = 0;
cia_mcr = 0;
for (i = 0; i < 8; i++) cia_mba[i] = 0;
cia_mba[0] = cia_calc_mba0 (MEMSIZE);
for (i = 0; i < 4; i++) {
    cia_mbm[i] = 0;
    cia_wbase[i] = 0;
    cia_wmask[i] = 0;
    cia_tbase[i] = 0;
    }
cia_wdac = 0;
pyxis_int_req = 0;
pyxis_int_level = 0;
pyxis_int_mask = 0;
pyxis_int_hilo = 0;
pyxis_int_route = 0;
pyxis_gpo = 0;
pyxis_int_cnfg = 0;
pyxis_rt_count = 0;
pyxis_int_iic_ctrl:
pyxis_eval_irq ();
return SCPE_OK;
}

/* ======================================================================
   Milestone 4 & 5: ISA Devices (8259A PIC, 8254 PIT, MC146818 RTC, 16550A UART)
   ====================================================================== */

static void pic_eval_irq (void)
{
uint8 s_pend = pic_slave.irr & ~pic_slave.imr;
uint8 m_pend;

if (s_pend) pic_master.irr |= (1u << 2);
else pic_master.irr &= ~(1u << 2);

m_pend = pic_master.irr & ~pic_master.imr;
pyxis_set_irq (7u, (m_pend != 0));
}

static void isa_set_irq (uint32 irq, t_bool active)
{
if (irq < 8) {
    if (active) pic_master.irr |= (1u << irq);
    else pic_master.irr &= ~(1u << irq);
    }
else if (irq < 16) {
    if (active) pic_slave.irr |= (1u << (irq - 8));
    else pic_slave.irr &= ~(1u << (irq - 8));
    }
pic_eval_irq ();
}

void isa_set_irq_ext (uint32 irq, t_bool active)
{
isa_set_irq (irq, active);
}

static uint8 pic_iack (void)
{
uint8 m_pend = pic_master.irr & ~pic_master.imr;
uint32 i, j;

for (i = 0; i < 8; i++) {
    if (m_pend & (1u << i)) {
        if (i == 2) {
            uint8 s_pend = pic_slave.irr & ~pic_slave.imr;
            for (j = 0; j < 8; j++) {
                if (s_pend & (1u << j)) {
                    pic_slave.irr &= ~(1u << j);
                    pic_slave.isr |= (1u << j);
                    pic_master.isr |= (1u << 2);
                    pic_eval_irq ();
                    return (uint8) (pic_slave.vector_base + j);
                    }
                }
            }
        pic_master.irr &= ~(1u << i);
        pic_master.isr |= (1u << i);
        pic_eval_irq ();
        return (uint8) (pic_master.vector_base + i);
        }
    }
return (uint8) (pic_master.vector_base + 7);
}

static uint8 pic_rd (PIC8259 *p, uint32 off)
{
if (off == 0) {
    if (p->ocw3 & 0x04) {                               /* Poll mode */
        uint8 pend = p->irr & ~p->imr;
        uint32 i;
        for (i = 0; i < 8; i++) {
            if (pend & (1u << i)) return (uint8) (0x80 | i);
            }
        return 0;
        }
    if ((p->ocw3 & 0x03) == 0x03) return p->isr;
    return p->irr;
    }
return p->imr;
}

static void pic_wr (PIC8259 *p, uint32 off, uint8 val)
{
if (off == 0) {
    if (val & 0x10) {                                   /* ICW1 */
        p->icw1 = val;
        p->icw_step = 1;
        p->imr = 0;
        p->isr = 0;
        }
    else if ((val & 0x18) == 0x08) {                    /* OCW3 */
        p->ocw3 = val;
        }
    else if ((val & 0x18) == 0x00) {                    /* OCW2 */
        uint8 cmd = (val >> 5) & 7;
        if (cmd == 1) {                                 /* Non-specific EOI */
            uint32 i;
            for (i = 0; i < 8; i++) {
                if (p->isr & (1u << i)) {
                    p->isr &= ~(1u << i);
                    break;
                    }
                }
            }
        else if (cmd == 3) {                            /* Specific EOI */
            p->isr &= ~(1u << (val & 7));
            }
        }
    }
else {
    if (p->icw_step == 1) {                             /* ICW2 */
        p->vector_base = val & 0xF8;
        p->icw_step = (p->icw1 & 0x02)? ((p->icw1 & 0x01)? 3: 0): 2;
        }
    else if (p->icw_step == 2) {                        /* ICW3 */
        p->icw3 = val;
        p->icw_step = (p->icw1 & 0x01)? 3: 0;
        }
    else if (p->icw_step == 3) {                        /* ICW4 */
        p->icw4 = val;
        p->icw_step = 0;
        }
    else {                                              /* OCW1 (IMR) */
        p->imr = val;
        }
    }
pic_eval_irq ();
}

/* 8254 PIT Read / Write (shared alpha_isa.c; state declared above) */

static uint8 pit_rd (uint32 port)
{
return alpha_pit_rd (&miata_pit, port);
}

static void pit_wr (uint32 port, uint8 val)
{
sim_debug (CIA_DBG_IO, &cia_dev, "pit_wr port=0x%02X <- 0x%02X\n", port, val);
alpha_pit_wr (&miata_pit, port, val);
}

/* MC146818 / Dallas DS1287 TOY RTC & CMOS NVRAM (Ports 0x70-0x73) */

extern UNIT rtc_unit;

#define RTC_MODEL_DS1287        0
#define RTC_MODEL_MC146818      1
static uint32 rtc_model = RTC_MODEL_DS1287;
static uint32 rtc_tick_div = 0;

/* DEC OSF/1 SRM TOY epoch: CMOS year = (year - 1952).
 * DEC Alpha ARC / Windows NT epoch ([EB164] / HALEB164.DLL): CMOS year = (year - 1980). */
#define ALPHA_UNIX_YEAR_OFFSET  52
#define ALPHA_ARC_YEAR_OFFSET   80
#define RTC_EPOCH_AUTO          0
#define RTC_EPOCH_SRM           1
#define RTC_EPOCH_ARC           2

extern uint32 pal_type;
static uint32 rtc_epoch = RTC_EPOCH_AUTO;
static t_int64 rtc_host_offset = 0;

static t_bool rtc_use_arc_epoch (void)
{
if (rtc_epoch == RTC_EPOCH_ARC) return TRUE;
if (rtc_epoch == RTC_EPOCH_SRM) return FALSE;
return (pal_type == PAL_NT);
}

static uint8 rtc_enc (int v, t_bool bin) { return alpha_rtc_enc (v, bin); }
static int rtc_dec (uint8 v, t_bool bin) { return alpha_rtc_dec (v, bin); }

static void rtc_sync_to_ram (void)
{
struct timespec now;
struct tm tm_val;
time_t t;
t_bool bin = (rtc_ram[0x0B] & 0x04) != 0;
t_bool hr24 = (rtc_ram[0x0B] & 0x02) != 0;
int yr_full, yr_srm, hr;

sim_rtcn_get_time (&now, TMR_CLK);
t = (time_t) ((t_int64) now.tv_sec + rtc_host_offset);
#if defined (_WIN32)
{
    struct tm *ptm = localtime (&t);
    if (ptm == NULL) return;
    tm_val = *ptm;
}
#else
if (localtime_r (&t, &tm_val) == NULL)
    return;
#endif
yr_full = tm_val.tm_year + 1900;
yr_srm = rtc_use_arc_epoch ()?
         ((tm_val.tm_year >= ALPHA_ARC_YEAR_OFFSET)?
          (tm_val.tm_year - ALPHA_ARC_YEAR_OFFSET): (yr_full % 100)):
         ((tm_val.tm_year >= ALPHA_UNIX_YEAR_OFFSET)?
          (tm_val.tm_year - ALPHA_UNIX_YEAR_OFFSET): (yr_full % 100));
hr = tm_val.tm_hour;
rtc_ram[0x00] = rtc_enc (tm_val.tm_sec, bin);
rtc_ram[0x02] = rtc_enc (tm_val.tm_min, bin);
if (hr24)
    rtc_ram[0x04] = rtc_enc (hr, bin);
else {
    t_bool pm = hr >= 12;
    int h12 = hr % 12;
    if (h12 == 0) h12 = 12;
    rtc_ram[0x04] = rtc_enc (h12, bin) | (pm? 0x80: 0);
    }
rtc_ram[0x06] = rtc_enc (tm_val.tm_wday + 1, bin);
rtc_ram[0x07] = rtc_enc (tm_val.tm_mday, bin);
rtc_ram[0x08] = rtc_enc (tm_val.tm_mon + 1, bin);
rtc_ram[0x09] = rtc_enc (yr_srm, bin);
rtc_ram[0x32] = rtc_enc (yr_full / 100, bin);
}

static void rtc_update_offset_from_ram (void)
{
struct timespec now;
struct tm tm_set;
t_bool bin = (rtc_ram[0x0B] & 0x04) != 0;
t_bool hr24 = (rtc_ram[0x0B] & 0x02) != 0;
int hr_raw, yr;
time_t t_set;

memset (&tm_set, 0, sizeof (tm_set));
tm_set.tm_sec  = rtc_dec (rtc_ram[0x00], bin);
tm_set.tm_min  = rtc_dec (rtc_ram[0x02], bin);
hr_raw = rtc_dec (rtc_ram[0x04] & 0x7F, bin);
if (!hr24) {
    if (hr_raw == 12) hr_raw = 0;
    if (rtc_ram[0x04] & 0x80) hr_raw += 12;
    }
tm_set.tm_hour = hr_raw;
tm_set.tm_mday = rtc_dec (rtc_ram[0x07], bin);
tm_set.tm_mon  = rtc_dec (rtc_ram[0x08], bin) - 1;
yr = rtc_dec (rtc_ram[0x09], bin);
if (rtc_use_arc_epoch ())
    tm_set.tm_year = yr + ALPHA_ARC_YEAR_OFFSET;
else
    tm_set.tm_year = yr + ALPHA_UNIX_YEAR_OFFSET;
tm_set.tm_isdst = -1;
t_set = mktime (&tm_set);
if (t_set != (time_t) -1) {
    sim_rtcn_get_time (&now, TMR_CLK);
    rtc_host_offset = (t_int64) t_set - (t_int64) now.tv_sec;
    }
}

static uint8 rtc_rd (uint32 port)
{
uint8 idx, val;

if ((port & 3) == 0) return rtc_idx;
if ((port & 3) == 2) return rtc_ext_idx;
idx = ((port & 3) == 1)? (rtc_idx & 0x7F): (0x80 | (rtc_ext_idx & 0x7F));
if (((idx <= 0x09) || (idx == 0x32)) && !(rtc_ram[0x0B] & 0x80))
    rtc_sync_to_ram ();
val = rtc_ram[idx];
if (idx == 0x0A) {
    if (!(rtc_ram[0x0B] & 0x80u) && (rtc_tick_div >= 1020u))
        val |= 0x80u;                                   /* UIP = 1 (~4ms before 1Hz tick) */
    else
        val &= 0x7Fu;                                   /* UIP = 0 */
    }
else if (idx == 0x0C) {
    /* Reading Reg C clears interrupt flags (PF/AF/UF/IRQF) and deasserts IRQ8 */
    rtc_ram[0x0C] = 0;
    int_req[2] &= ~1u;
    isa_set_irq (8, FALSE);
    /* Allow >=2000 instructions between catchup ticks so 1024Hz OpenVMS
     * EXE$HWCLKINT (~300 Alpha instructions) cannot starve guest progress. */
    sim_rtcn_tick_ack (2000, TMR_CLK);
    }
else if (idx == 0x0D) {
    val = 0x80;                                         /* VRT = 1 (DS1287/MC146818 valid RAM & time) */
    }
sim_debug (CIA_DBG_RTC, &cia_dev, "rtc_rd idx=0x%02X -> 0x%02X\n", idx, val);
return val;
}

static void rtc_update_irq_line (void)
{
uint8 pending = (uint8) (rtc_ram[0x0C] & (rtc_ram[0x0B] & 0x70u));
if (pending) {
    rtc_ram[0x0C] |= 0x80u;                             /* IRQF */
    if (pal_type != PAL_NT)
        isa_set_irq (8, TRUE);
    }
else {
    rtc_ram[0x0C] &= ~0x80u;
    if (pal_type != PAL_NT)
        isa_set_irq (8, FALSE);
    }
}

static t_bool rtc_alarm_match (uint8 cur, uint8 alm)
{
if (alm >= 0xC0u) return TRUE;                          /* DS1287/MC146818 "don't care" wildcard */
return cur == alm;
}

static void rtc_wr (uint32 port, uint8 val)
{
uint8 idx, prev_b;

if ((port & 3) == 0) {
    rtc_idx = val & 0x7F;
    return;
    }
if ((port & 3) == 2) {
    rtc_ext_idx = val & 0x7F;
    return;
    }
idx = ((port & 3) == 1)? (rtc_idx & 0x7F): (0x80 | (rtc_ext_idx & 0x7F));
if (idx == 0x0C || idx == 0x0D) return;                 /* RO registers */
sim_debug (CIA_DBG_RTC, &cia_dev, "rtc_wr idx=0x%02X <- 0x%02X\n", idx, val);
prev_b = rtc_ram[0x0B];
rtc_ram[idx] = val;
if (idx == 0x0B) {
    if (!(val & 0x40))
        int_req[2] &= ~1u;
    rtc_update_irq_line ();
    if ((prev_b & 0x80) && !(val & 0x80))
        rtc_update_offset_from_ram ();
    }
else if ((idx <= 0x09 || idx == 0x32) && !(rtc_ram[0x0B] & 0x80)) {
    if (idx == 0x00 || idx == 0x02 || idx == 0x04 ||
        (idx >= 0x06 && idx <= 0x09) || idx == 0x32)
        rtc_update_offset_from_ram ();
    }
}

t_stat rtc_svc (UNIT *uptr)
{
int32 t = sim_rtcn_calb (1024, TMR_CLK);
uint8 rs = rtc_ram[0x0A] & 0x0Fu;
sim_activate (uptr, t);

/* Periodic Interrupt Flag (PF = 0x40) when oscillator enabled (DV=010) & RS != 0 */
if (rs != 0 && ((rtc_ram[0x0A] & 0x70u) == 0x20u)) {
    rtc_ram[0x0C] |= 0x40u;
    int_req[2] |= 1u;
    alpha_irq_dirty = 1u;
    }
/* 1 Hz Update-Ended (UF=0x10) & DS1287 Alarm match (AF=0x20) */
if (++rtc_tick_div >= 1024u) {
    rtc_tick_div = 0;
    if (!(rtc_ram[0x0B] & 0x80u)) {
        rtc_sync_to_ram ();
        rtc_ram[0x0C] |= 0x10u;                         /* UF: Update-ended flag */
        if (rtc_alarm_match (rtc_ram[0x00], rtc_ram[0x01]) &&
            rtc_alarm_match (rtc_ram[0x02], rtc_ram[0x03]) &&
            rtc_alarm_match (rtc_ram[0x04], rtc_ram[0x05]))
            rtc_ram[0x0C] |= 0x20u;                     /* AF: Alarm flag */
        }
    }
rtc_update_irq_line ();
if ((rtc_ram[0x0C] & 0x80u) == 0 && (rtc_ram[0x0B] & 0x40u)) {
    rtc_ram[0x0C] |= 0x80u;
    if (pal_type != PAL_NT)
        isa_set_irq (8, TRUE);
    }
return SCPE_OK;
}

t_stat rtc_reset (DEVICE *dptr)
{
int32 t;
(void) dptr;
sim_register_clock_unit_tmr (&rtc_unit, TMR_CLK);
rtc_idx = 0;
rtc_ext_idx = 0;
rtc_host_offset = 0;
rtc_tick_div = 0;
rtc_ram[0x01] = 0x00;                                   /* Alarm Sec */
rtc_ram[0x03] = 0x00;                                   /* Alarm Min */
rtc_ram[0x05] = 0x00;                                   /* Alarm Hour */
rtc_ram[0x0A] = 0x26;                                   /* 32.768kHz, 1024Hz */
rtc_ram[0x0B] = 0x06;                                   /* Binary, 24-hour */
rtc_ram[0x0C] = 0x00;
rtc_ram[0x0D] = 0x80;                                   /* VRT = 1 */
rtc_sync_to_ram ();
t = sim_rtcn_init_unit (&rtc_unit, 25000, TMR_CLK);
sim_activate (&rtc_unit, t);
return SCPE_OK;
}

static t_stat rtc_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
rtc_model = (uint32) val;
return SCPE_OK;
}

static t_stat rtc_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s", (rtc_model == RTC_MODEL_DS1287)?
         "Dallas DS1287/DS12887 RTC + 256B NVRAM":
         "Motorola MC146818 TOY RTC + 256B NVRAM");
return SCPE_OK;
}

static t_stat rtc_set_epoch (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == 0) return SCPE_ARG;
if (strcmp (cptr, "AUTO") == 0 || strcmp (cptr, "auto") == 0)
    rtc_epoch = RTC_EPOCH_AUTO;
else if (strcmp (cptr, "SRM") == 0 || strcmp (cptr, "srm") == 0)
    rtc_epoch = RTC_EPOCH_SRM;
else if (strcmp (cptr, "ARC") == 0 || strcmp (cptr, "arc") == 0)
    rtc_epoch = RTC_EPOCH_ARC;
else return SCPE_ARG;
rtc_sync_to_ram ();
return SCPE_OK;
}

static t_stat rtc_show_epoch (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
if (rtc_epoch == RTC_EPOCH_SRM)
    fprintf (st, "EPOCH=SRM (+52)");
else if (rtc_epoch == RTC_EPOCH_ARC)
    fprintf (st, "EPOCH=ARC (2-digit year + CMOS 0x32 century)");
else
    fprintf (st, "EPOCH=AUTO (active: %s)", rtc_use_arc_epoch ()? "ARC": "SRM");
return SCPE_OK;
}

UNIT rtc_unit = { UDATA (&rtc_svc, UNIT_IDLE, 0) };

REG rtc_reg[] = {
    { HRDATA (IDX, rtc_idx, 8) },
    { HRDATA (EXT_IDX, rtc_ext_idx, 8) },
    { DRDATA (MODEL, rtc_model, 2) },
    { DRDATA (EPOCH, rtc_epoch, 2) },
    { HRDATA (REGA, rtc_ram[0x0A], 8) },
    { HRDATA (REGB, rtc_ram[0x0B], 8) },
    { HRDATA (REGC, rtc_ram[0x0C], 8) },
    { HRDATA (REGD, rtc_ram[0x0D], 8) },
    { BRDATA (NVRAM, rtc_ram, 16, 8, 256) },
    { NULL }
    };

static const char *rtc_description (DEVICE *dptr)
{
(void) dptr;
return "Motorola MC146818 / Dallas DS1287 real-time clock / calendar with alarm, 256B NVRAM (ISA 0x70-0x73, IRQ 8)";
}

static MTAB rtc_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "MODEL", NULL,
      NULL, &rtc_show_model, NULL, "Display active RTC/NVRAM hardware model" },
    { MTAB_XTD|MTAB_VDV, RTC_MODEL_DS1287, NULL, "DS1287",
      &rtc_set_model, NULL, NULL, "Select Dallas DS1287/DS12887 RTC (Miata default)" },
    { MTAB_XTD|MTAB_VDV, RTC_MODEL_MC146818, NULL, "MC146818",
      &rtc_set_model, NULL, NULL, "Select Motorola MC146818 TOY RTC" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "EPOCH", "EPOCH",
      &rtc_set_epoch, &rtc_show_epoch, NULL, "Select RTC year epoch (AUTO|SRM|ARC)" },
    { MTAB_XTD|MTAB_VDV, 0, "ISA 0x70-0x73, IRQ 8", NULL,
      NULL, NULL, NULL, "Display RTC I/O ports and IRQ" },
    { 0 }
    };

DEVICE rtc_dev = {
    "RTC", &rtc_unit, rtc_reg, rtc_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &rtc_reset,
    NULL, NULL, NULL,
    NULL, 0, 0, NULL, NULL, NULL,
    NULL, NULL, NULL, &rtc_description
    };

/* 16550A Dual Serial Console UART (COM1 0x3F8 IRQ4, COM2 0x2F8 IRQ3) */

#define UART_LSR_DR     0x01                            /* Data Ready */
#define UART_LSR_THRE   0x20                            /* TX Holding Empty */
#define UART_LSR_TEMT   0x40                            /* Transmitter Empty */
#define UART_IER_ERBFI  0x01                            /* RX data int enb */
#define UART_IER_ETBEI  0x02                            /* TX empty int enb */

static void uart_eval_irq (uint32 idx)
{
UART16550 *u = &com_uart[idx & 1];
uint8 fifo_en = (u->fcr & 1)? 0xC0: 0x00;

if ((u->ier & UART_IER_ERBFI) && (u->lsr & UART_LSR_DR)) {
    u->iir = fifo_en | 0x04;                            /* RX data available */
    isa_set_irq (u->irq, TRUE);
    }
else if ((u->ier & UART_IER_ETBEI) && u->thre_ip) {
    u->iir = fifo_en | 0x02;                            /* THRE interrupt */
    isa_set_irq (u->irq, TRUE);
    }
else {
    u->iir = fifo_en | 0x01;                            /* No interrupt */
    isa_set_irq (u->irq, FALSE);
    }
}

extern UNIT tti_units[3];
static t_stat com_tx_svc (UNIT *uptr);

static void uart_rx_push (uint32 idx, uint8 ch)
{
UART16550 *u = &com_uart[idx & 1];
if (u->rx_cnt < UART_RX_FIFO_SZ) {
    u->rx_fifo[u->rx_tail] = ch;
    u->rx_tail = (uint8) ((u->rx_tail + 1) % UART_RX_FIFO_SZ);
    u->rx_cnt++;
    }
u->rbr = u->rx_fifo[u->rx_head];
u->lsr |= UART_LSR_DR;
alpha_smp_note_uart_activity ();
uart_eval_irq (idx);
}

static uint8 uart_rd (uint32 idx, uint32 off)
{
UART16550 *u = &com_uart[idx & 1];
uint8 val = 0;

switch (off & 7) {
    case 0:                                             /* RBR / DLL */
        if (u->lcr & 0x80) return u->dll;
        if (u->rx_cnt > 0) {
            val = u->rx_fifo[u->rx_head];
            u->rx_head = (uint8) ((u->rx_head + 1) % UART_RX_FIFO_SZ);
            u->rx_cnt--;
            }
        else {
            val = u->rbr;
            }
        if (u->rx_cnt > 0) {
            u->rbr = u->rx_fifo[u->rx_head];
            u->lsr |= UART_LSR_DR;
            }
        else {
            u->lsr &= ~UART_LSR_DR;
            }
        uart_eval_irq (idx);
        return val;
    case 1:                                             /* IER / DLM */
        if (u->lcr & 0x80) return u->dlm;
        return u->ier;
    case 2:                                             /* IIR */
        val = u->iir;
        if ((val & 0x0F) == 0x02) {                     /* Reading IIR clears THRE */
            u->thre_ip = 0;
            uart_eval_irq (idx);
            }
        return val;
    case 3:                                             /* LCR */
        return u->lcr;
    case 4:                                             /* MCR */
        return u->mcr;
    case 5:                                             /* LSR */
        if ((idx & 1) == 0) alpha_smp_note_uart_poll ((u->lsr & UART_LSR_DR) == 0);
        return u->lsr;
    case 6:                                             /* MSR */
        return u->msr;
    case 7:                                             /* SCR */
        return u->scr;
    }
return 0;
}

static TMLN com2_ldsc = { 0 };
static TMXR com2_desc = { 1, 0, 0, &com2_ldsc };

static void uart_wr (uint32 idx, uint32 off, uint8 val)
{
UART16550 *u = &com_uart[idx & 1];

switch (off & 7) {
    case 0:                                             /* THR / DLL */
        if (u->lcr & 0x80) {
            u->dll = val;
            return;
            }
        u->thr = val;
        if ((idx & 1) == 0) alpha_smp_note_uart_activity ();
        if (u->mcr & 0x10) {                            /* Loopback mode? */
            uart_rx_push (idx, val);
            }
        else if (idx == 0) {                            /* COM1 -> SIMH console */
            sim_putchar (val);
            }
        else if ((idx == 1) && com2_ldsc.conn) {        /* COM2 -> telnet mux */
            tmxr_putc_ln (&com2_ldsc, val);
            tmxr_poll_tx (&com2_desc);
            }
        /* Keep LSR THRE|TEMT set so polled callers never stall, but defer the
           THRE interrupt via com_tx_svc so SRM CCB_PUTS returns before IRQ 4
           fires (otherwise OPDRIVER's TX ISR recurses on CCB_PUTS). */
        u->lsr |= (UART_LSR_THRE | UART_LSR_TEMT);
        u->thre_ip = 0;
        uart_eval_irq (idx);
        sim_cancel (&tti_units[1 + (idx & 1)]);
        sim_activate (&tti_units[1 + (idx & 1)], tti_units[1 + (idx & 1)].wait);
        break;
    case 1:                                             /* IER / DLM */
        if (u->lcr & 0x80) {
            u->dlm = val;
            return;
            }
        u->ier = val & 0x0F;
        if (u->ier & UART_IER_ETBEI) {
            sim_cancel (&tti_units[1 + (idx & 1)]);
            u->thre_ip = 1;
            }
        else {
            u->thre_ip = 0;
            sim_cancel (&tti_units[1 + (idx & 1)]);
            }
        uart_eval_irq (idx);
        break;
    case 2:                                             /* FCR */
        u->fcr = val;
        if (val & 0x02) {
            u->rx_head = 0;
            u->rx_tail = 0;
            u->rx_cnt = 0;
            u->lsr &= ~UART_LSR_DR;
            }
        uart_eval_irq (idx);
        break;
    case 3:                                             /* LCR */
        u->lcr = val;
        break;
    case 4:                                             /* MCR */
        u->mcr = val & 0x1F;
        break;
    case 7:                                             /* SCR */
        u->scr = val;
        break;
    default:
        break;
    }
}

static t_stat com_tx_svc (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - &tti_units[1]);
if (idx > 1) return SCPE_OK;
com_uart[idx].lsr |= (UART_LSR_THRE | UART_LSR_TEMT);
com_uart[idx].thre_ip = 1;
uart_eval_irq (idx);
return SCPE_OK;
}

t_stat tti_svc (UNIT *uptr)
{
static uint32 tti_last_active_ms = 0u;
static t_bool tti_sleeping = FALSE;
t_bool got_rx = FALSE;
int burst = 0;
t_stat stop_st = SCPE_OK;

while (burst++ < 16) {
    int32 c = sim_poll_kbd ();
    if (c < SCPE_KFLAG) {
        if (c != SCPE_OK)
            stop_st = c;
        break;
        }
    got_rx = TRUE;
    if (c & SCPE_BREAK) c = 0;
    else c = c & 0x7F;
    uart_rx_push (0, (uint8) c);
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
else if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 20) != SCPE_OK)
    sim_activate (uptr, uptr->wait);
return stop_st;
}

t_stat tti_reset (DEVICE *dptr)
{
uint32 i;
(void) dptr;
sim_cancel (&tti_units[1]);
sim_cancel (&tti_units[2]);
for (i = 0; i < 2; i++) {
    memset (&com_uart[i], 0, sizeof (UART16550));
    com_uart[i].iir = 0x01;
    com_uart[i].lsr = UART_LSR_THRE | UART_LSR_TEMT;
    com_uart[i].msr = 0xB0;                             /* CTS | DSR | DCD */
    com_uart[i].dll = 0x0C;                             /* 9600 baud default */
    com_uart[i].irq = (i == 0)? 4: 3;
    }
if (tti_units[0].wait == 0) tti_units[0].wait = 5000;
if (alpha_periph_sleep_enabled ())
    sim_activate_after (&tti_units[0], ALPHA_SLEEP_SER_ACTIVE_US);
else if (sim_clock_coschedule_tmr (&tti_units[0], TMR_CLK, 20) != SCPE_OK)
    sim_activate (&tti_units[0], tti_units[0].wait);
return SCPE_OK;
}

UNIT tti_units[3] = {
    { UDATA (&tti_svc, UNIT_IDLE, 0), 5000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 }
    };

REG tti_reg[] = {
    { HRDATA (RBR, com_uart[0].rbr, 8) },
    { HRDATA (THR, com_uart[0].thr, 8) },
    { HRDATA (IER, com_uart[0].ier, 8) },
    { HRDATA (IIR, com_uart[0].iir, 8) },
    { HRDATA (FCR, com_uart[0].fcr, 8) },
    { HRDATA (LCR, com_uart[0].lcr, 8) },
    { HRDATA (MCR, com_uart[0].mcr, 8) },
    { HRDATA (LSR, com_uart[0].lsr, 8) },
    { HRDATA (MSR, com_uart[0].msr, 8) },
    { HRDATA (SCR, com_uart[0].scr, 8) },
    { HRDATA (DLL, com_uart[0].dll, 8) },
    { HRDATA (DLM, com_uart[0].dlm, 8) },
    { NULL }
    };

static const char *tti_description (DEVICE *dptr)
{
(void) dptr;
return "NS16550A asynchronous serial console controller COM1 (ISA 0x3F8-0x3FF, IRQ 4)";
}

static MTAB tti_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "NS16550A Serial Console (COM1)", NULL,
      NULL, NULL, NULL, "Display COM1 UART model" },
    { MTAB_XTD|MTAB_VDV, 0, "ISA 0x3F8-0x3FF, IRQ 4", NULL,
      NULL, NULL, NULL, "Display COM1 I/O port and IRQ" },
    { 0 }
    };

DEVICE tti_dev = {
    "TTI", tti_units, tti_reg, tti_mod,
    3, 16, 8, 1, 16, 8,
    NULL, NULL, &tti_reset,
    NULL, NULL, NULL,
    NULL, 0, 0, NULL, NULL, NULL,
    NULL, NULL, NULL, &tti_description
    };

/* COM2 (16550 ACE1 @ 0x2F8, IRQ 3) backed by SIMH TMXR */

extern UNIT com2_unit;

static t_stat com2_svc (UNIT *uptr)
{
static uint32 com2_last_active_ms = 0u;
static t_bool com2_sleeping = FALSE;
int32 ln, c;
t_bool active_io = FALSE;

if ((uptr->flags & UNIT_ATT) == 0)
    return SCPE_OK;
ln = tmxr_poll_conn (&com2_desc);
if (ln >= 0) {
    com2_ldsc.rcve = 1;
    active_io = TRUE;
    }
tmxr_poll_rx (&com2_desc);
if (com2_ldsc.conn) {
    active_io = TRUE;
    if (com_uart[1].rx_cnt < UART_RX_FIFO_SZ) {
        c = tmxr_getc_ln (&com2_ldsc);
        if (c & TMXR_VALID)
            uart_rx_push (1, (uint8) (c & 0xFF));
        }
    }
tmxr_poll_tx (&com2_desc);
if (alpha_periph_sleep_enabled ()) {
    uint32 now = sim_os_msec ();
    t_bool active;
    if (active_io)
        com2_last_active_ms = now;
    active = active_io || (com2_last_active_ms != 0u &&
                           (uint32) (now - com2_last_active_ms) < ALPHA_SLEEP_SER_ACTIVE_MS);
    if (active) {
        if (com2_sleeping) {
            com2_sleeping = FALSE;
            ALPHA_SLEEP_TRACE ("COM2 idle -> active (%uus)", ALPHA_SLEEP_SER_ACTIVE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_ACTIVE_US);
        }
    else {
        if (!com2_sleeping) {
            com2_sleeping = TRUE;
            ALPHA_SLEEP_TRACE ("COM2 active -> idle (%uus)", ALPHA_SLEEP_SER_IDLE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_IDLE_US);
        }
    }
else if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 20) != SCPE_OK)
    sim_activate (uptr, uptr->wait);
return SCPE_OK;
}

static t_stat com2_attach (UNIT *uptr, CONST char *cptr)
{
t_stat st = tmxr_attach (&com2_desc, uptr, cptr);
if (st == SCPE_OK) {
    com2_ldsc.rcve = 1;
    if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 20) != SCPE_OK)
        sim_activate (uptr, uptr->wait);
    }
return st;
}

static t_stat com2_detach (UNIT *uptr)
{
sim_cancel (uptr);
return tmxr_detach (&com2_desc, uptr);
}

static t_stat com2_reset (DEVICE *dptr)
{
(void) dptr;
tmxr_reset_ln (&com2_ldsc);
if (com2_desc.master != INVALID_SOCKET) {
    com2_ldsc.rcve = 1;
    if (sim_clock_coschedule_tmr (&com2_unit, TMR_CLK, 20) != SCPE_OK)
        sim_activate (&com2_unit, com2_unit.wait);
    }
return SCPE_OK;
}

UNIT com2_unit = { UDATA (&com2_svc, UNIT_IDLE | UNIT_ATTABLE | UNIT_DISABLE, 0), 20000 };

static const char *com2_description (DEVICE *dptr)
{
(void) dptr;
return "NS16550A asynchronous serial controller COM2 over TMXR (ISA 0x2F8-0x2FF, IRQ 3)";
}

static MTAB com2_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "NS16550A Serial Port (COM2)", NULL,
      NULL, NULL, NULL, "Display COM2 UART model" },
    { MTAB_XTD|MTAB_VDV, 0, "ISA 0x2F8-0x2FF, IRQ 3", NULL,
      NULL, NULL, NULL, "Display COM2 I/O port and IRQ" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 1, "LOG", "LOG",
      &tmxr_set_log, &tmxr_show_log, &com2_desc, "Enable COM2 session logging" },
    { MTAB_XTD|MTAB_VDV|MTAB_NC, 0, NULL, "NOLOG",
      &tmxr_set_nolog, NULL, &com2_desc, "Disable COM2 session logging" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO, 0, "CONNECTIONS", NULL,
      NULL, &tmxr_show_cstat, &com2_desc, "Show COM2 connections" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO, 0, "SUMMARY", NULL,
      NULL, &tmxr_show_summ, &com2_desc, "Show COM2 summary" },
    { 0 }
    };

DEVICE com2_dev = {
    "COM2", &com2_unit, NULL, com2_mod,
    1, 10, 31, 1, 8, 8,
    &tmxr_ex, &tmxr_dep, &com2_reset,
    NULL, &com2_attach, &com2_detach,
    NULL, DEV_MUX | DEV_DISABLE, 0,
    NULL, NULL, NULL, NULL, &tmxr_attach_help, NULL, &com2_description
    };

/* ISA Bridge / PIC / PIT Device Reset & State Inspection */

t_stat isa_reset (DEVICE *dptr)
{
uint32 i;
(void) dptr;
memset (&pic_master, 0, sizeof (PIC8259));
memset (&pic_slave, 0, sizeof (PIC8259));
pic_master.vector_base = 0x08;
pic_slave.vector_base = 0x70;
pic_master.imr = 0xFB;                                  /* Unmask IRQ2 cascade */
pic_slave.imr = 0xFF;
pic_elcr[0] = 0;
pic_elcr[1] = 0;
for (i = 0; i < 3; i++) {
    memset (&miata_pit.ch[i], 0, sizeof (ALPHA_PIT_CH));
    miata_pit.ch[i].reload = 0xFFFF;
    miata_pit.ch[i].count = 0xFFFF;
    miata_pit.ch[i].rw_mode = 3;
    miata_pit.ch[i].out = 1;
    }
port_b_61 = 0x20;
eb164_irq_mask[0] = eb164_irq_mask[1] = eb164_irq_mask[2] = 0xFFu;
eb164_nvram_init ();
int_req[0] = 0;
/* Initialize SMC FDC37C935 Ultra Super I/O configuration table */
superio_unlocked = 0;
superio_idx = 0;
superio_ldn = 0;
memset (superio_global, 0, sizeof (superio_global));
memset (superio_dev_regs, 0, sizeof (superio_dev_regs));
superio_global[0x20] = 0x02;                            /* FDC37C935 Device ID */
superio_global[0x21] = 0x01;                            /* Revision */
superio_global[0x22] = 0xFF;                            /* Power control: all enabled */
superio_dev_regs[0][0x30] = 0x01;                       /* LDN 0: FDC 0x3F0 IRQ6 DRQ2 */
superio_dev_regs[0][0x60] = 0x03; superio_dev_regs[0][0x61] = 0xF0;
superio_dev_regs[0][0x70] = 0x06; superio_dev_regs[0][0x74] = 0x02;
superio_dev_regs[3][0x30] = 0x01;                       /* LDN 3: LPT1 0x378 IRQ7 */
superio_dev_regs[3][0x60] = 0x03; superio_dev_regs[3][0x61] = 0x78;
superio_dev_regs[3][0x70] = 0x07;
superio_dev_regs[4][0x30] = 0x01;                       /* LDN 4: COM1 0x3F8 IRQ4 */
superio_dev_regs[4][0x60] = 0x03; superio_dev_regs[4][0x61] = 0xF8;
superio_dev_regs[4][0x70] = 0x04;
superio_dev_regs[5][0x30] = 0x01;                       /* LDN 5: COM2 0x2F8 IRQ3 */
superio_dev_regs[5][0x60] = 0x02; superio_dev_regs[5][0x61] = 0xF8;
superio_dev_regs[5][0x70] = 0x03;
superio_dev_regs[6][0x30] = 0x01;                       /* LDN 6: DS1287 RTC 0x70 IRQ8 */
superio_dev_regs[6][0x60] = 0x00; superio_dev_regs[6][0x61] = 0x70;
superio_dev_regs[6][0x70] = 0x08;
superio_dev_regs[7][0x30] = 0x01;                       /* LDN 7: PS/2 KBC 0x60 IRQ1/12 */
superio_dev_regs[7][0x60] = 0x00; superio_dev_regs[7][0x61] = 0x60;
superio_dev_regs[7][0x70] = 0x01; superio_dev_regs[7][0x72] = 0x0C;
lpt_data = 0;
lpt_stat = 0xDF;
lpt_ctrl = 0x0C;
return SCPE_OK;
}

UNIT isa_unit = { UDATA (NULL, 0, 0) };

REG isa_reg[] = {
    { HRDATA (M_IMR, pic_master.imr, 8) },
    { HRDATA (M_IRR, pic_master.irr, 8) },
    { HRDATA (M_ISR, pic_master.isr, 8) },
    { HRDATA (M_VEC, pic_master.vector_base, 8) },
    { HRDATA (S_IMR, pic_slave.imr, 8) },
    { HRDATA (S_IRR, pic_slave.irr, 8) },
    { HRDATA (S_ISR, pic_slave.isr, 8) },
    { HRDATA (S_VEC, pic_slave.vector_base, 8) },
    { HRDATA (PORT61, port_b_61, 8) },
    { HRDATA (SIO_LDN, superio_ldn, 8) },
    { HRDATA (SIO_IDX, superio_idx, 8) },
    { HRDATA (LPT_DATA, lpt_data, 8) },
    { HRDATA (LPT_STAT, lpt_stat, 8) },
    { HRDATA (LPT_CTRL, lpt_ctrl, 8) },
    { NULL }
    };

static const char *isa_description (DEVICE *dptr)
{
(void) dptr;
return "Intel 82378ZB SIO + SMC FDC37C935 Super I/O (8086:0484, PIC/PIT/LPT/UARTs)";
}

static MTAB isa_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Intel 82378ZB SIO + FDC37C935 Super I/O", NULL,
      NULL, NULL, NULL, "Display ISA bridge and Super I/O chipsets" },
    { MTAB_XTD|MTAB_VDV, 0, "PCI0 slot 7 fn 0 (8086:0484), SuperIO 0x3F0/0x370", NULL,
      NULL, NULL, NULL, "Display PCI location and Super I/O config ports" },
    { MTAB_XTD|MTAB_VDV, 0, "Dual 8259A PIC, 8254 PIT, LPT1 0x378", NULL,
      NULL, NULL, NULL, "Display integrated controllers" },
    { 0 }
    };

DEVICE isa_dev = {
    "ISA", &isa_unit, isa_reg, isa_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &isa_reset,
    NULL, NULL, NULL,
    NULL, 0, 0, NULL, NULL, NULL,
    NULL, NULL, NULL, &isa_description
    };

/* ======================================================================
   DKA Boot Disk / ISO Image Device & SRM Console Callback Bridge
   ====================================================================== */

UNIT dka_units[6] = {
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 0) },                  /* DKA0: Target 4 CD-ROM */
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 0) },                  /* DKA1: Target 0 RZ28 */
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE + UNIT_DIS, 0) }, /* DKA2: Target 1 RZ29 */
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE + UNIT_DIS, 0) }, /* DKA3: Target 2 RZ29 */
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE + UNIT_DIS, 0) }, /* DKA4: Target 3 DVD/CD */
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE + UNIT_DIS, 0) }  /* DKA5: Target 5 RZ1DF */
    };
#define dka_unit dka_units[0]
static uint32 dka_blk_sz[6] = { 2048u, 512u, 512u, 512u, 2048u, 512u };

/* Disk I/O and GZIP backing routines are unified in alpha_storage.c */

t_stat dka_attach (UNIT *uptr, CONST char *cptr)
{
if (uptr == &dka_units[0] || uptr == &dka_units[4])
    uptr->flags = uptr->flags | UNIT_RO;
return alpha_disk_attach (uptr, cptr, 512u);
}

t_stat dka_detach (UNIT *uptr)
{
return alpha_disk_detach (uptr);
}

static char alpha_boot_file[64] = "vmunix";
static char alpha_boot_flags[32] = "A";
static int32 alpha_boot_unit_sel = -1;                  /* -1 = AUTO (DKA0 -> DKA1 -> first attached) */
static t_bool srm_boot_pt_relocated = FALSE;            /* Reset per cold/warm boot via dka_reset() */
static UNIT *srm_ccb_chans[12] = { NULL };               /* Open SRM CCB I/O channels (1-based) */

/* Physical SCSI target and SRM unit-number table for dka_units[0..5].
   DEC SRM on Miata/PWS 433au places QLogic ISP1020 on PCI bus 1 slot 8 ("1008"),
   with target 4 as dka400 (boot CD/DVD) and targets 0..3,5 as dka0/100/200/300/500. */
static const uint32 dka_scsi_target[6] = { 4u, 0u, 1u, 2u, 3u, 5u };
static const char *const dka_srm_dev[6] = {
    "dka400.4.0.1008.0",
    "dka0.0.0.1008.0",
    "dka100.1.0.1008.0",
    "dka200.2.0.1008.0",
    "dka300.3.0.1008.0",
    "dka500.5.0.1008.0"
    };
static const char *const dka_srm_booted[6] = {
    "SCSI 0 1008 0 4 400 0 0",
    "SCSI 0 1008 0 0 0 0 0",
    "SCSI 0 1008 0 1 100 0 0",
    "SCSI 0 1008 0 2 200 0 0",
    "SCSI 0 1008 0 3 300 0 0",
    "SCSI 0 1008 0 5 500 0 0"
    };

static const char *const ide_srm_dev[4] = {
    "dqa0.0.0.1013.0",
    "dqa1.0.0.1013.0",
    "dqb0.0.0.1013.0",
    "dqb1.0.0.1013.0"
    };
static const char *const ide_srm_booted[4] = {
    "IDE 0 1013 0 0 0 0 0",
    "IDE 0 1013 0 1 0 0 0",
    "IDE 0 1013 1 0 0 0 0",
    "IDE 0 1013 1 1 0 0 0"
    };

static UNIT *srm_boot_unit (int uidx)
{
if (uidx >= 0 && uidx < 6)
    return &dka_units[uidx];
if (uidx >= 6 && uidx < 10)
    return alpha_ide_unit (uidx - 6);
return NULL;
}

static int alpha_resolve_boot_uidx (void)
{
int i;
if (alpha_boot_unit_sel >= 0 && alpha_boot_unit_sel < 10) {
    UNIT *u = srm_boot_unit (alpha_boot_unit_sel);
    if (u != NULL && (u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0 && u->fileref != NULL)
        return alpha_boot_unit_sel;
    }
for (i = 0; i < 6; i++) {
    UNIT *u = &dka_units[i];
    if ((u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0 && u->fileref != NULL)
        return i;
    }
for (i = 0; i < 4; i++) {
    UNIT *u = alpha_ide_unit (i);
    if (u != NULL && !(ide_dev.flags & DEV_DIS) &&
        (u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0 && u->fileref != NULL)
        return 6 + i;
    }
return -1;
}

static t_stat alpha_set_bootdev (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == '\0' || strcmp (cptr, "AUTO") == 0)
    alpha_boot_unit_sel = -1;
else if (strncmp (cptr, "DKA", 3) == 0 && cptr[3] >= '0' && cptr[3] <= '5' && cptr[4] == '\0')
    alpha_boot_unit_sel = cptr[3] - '0';
else if (strncmp (cptr, "IDE", 3) == 0 && cptr[3] >= '0' && cptr[3] <= '3' && cptr[4] == '\0')
    alpha_boot_unit_sel = 6 + (cptr[3] - '0');
else if (strncmp (cptr, "DQA", 3) == 0 && cptr[3] >= '0' && cptr[3] <= '1' && cptr[4] == '\0')
    alpha_boot_unit_sel = 6 + (cptr[3] - '0');
else if (strncmp (cptr, "DQB", 3) == 0 && cptr[3] >= '0' && cptr[3] <= '1' && cptr[4] == '\0')
    alpha_boot_unit_sel = 8 + (cptr[3] - '0');
else
    return SCPE_ARG;
return SCPE_OK;
}

static t_stat alpha_show_bootdev (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
if (alpha_boot_unit_sel < 0)
    fprintf (st, "bootdev=AUTO");
else if (alpha_boot_unit_sel >= 6 && alpha_boot_unit_sel < 10)
    fprintf (st, "bootdev=IDE%d", alpha_boot_unit_sel - 6);
else
    fprintf (st, "bootdev=DKA%d", alpha_boot_unit_sel);
return SCPE_OK;
}

static t_stat dka_reset (DEVICE *dptr)
{
(void) dptr;
/* Clear per-boot SRM PT relocation and open CCB channel bindings on RESET
   so warm reboots inside a single simulator process re-relocate cleanly. */
srm_boot_pt_relocated = FALSE;
memset (srm_ccb_chans, 0, sizeof (srm_ccb_chans));
return SCPE_OK;
}

static t_stat alpha_set_bootfile (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == '\0')
    strlcpy (alpha_boot_file, "", sizeof (alpha_boot_file));
else {
    size_t i;
    t_bool has_lower = FALSE;
    strlcpy (alpha_boot_file, cptr, sizeof (alpha_boot_file));
    for (i = 0; alpha_boot_file[i] != '\0'; i++) {
        if (islower ((unsigned char) alpha_boot_file[i]))
            has_lower = TRUE;
        }
    if (!has_lower) {
        for (i = 0; alpha_boot_file[i] != '\0'; i++)
            alpha_boot_file[i] = (char) tolower ((unsigned char) alpha_boot_file[i]);
        }
    }
return SCPE_OK;
}

static t_stat alpha_show_bootfile (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "bootfile=%s", alpha_boot_file[0] ? alpha_boot_file : "(empty)");
return SCPE_OK;
}

static t_stat alpha_set_bootflags (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == '\0')
    strlcpy (alpha_boot_flags, "", sizeof (alpha_boot_flags));
else
    strlcpy (alpha_boot_flags, cptr, sizeof (alpha_boot_flags));
return SCPE_OK;
}

static t_stat alpha_show_bootflags (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "bootflags=%s", alpha_boot_flags[0] ? alpha_boot_flags : "(empty)");
return SCPE_OK;
}

static t_stat dka_show_unit_info (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
static const struct {
    const char *model;
    const char *serial;
    } dka_info[6] = {
    { "DEC RRD46 CD-ROM", "DEC460004" },
    { "DEC RZ28 Disk",    "DEC280000" },
    { "DEC RZ29 Disk",    "DEC290001" },
    { "DEC RZ29 Disk",    "DEC290002" },
    { "DEC RRD47 CD-ROM", "DEC470003" },
    { "DEC RZ1DF Disk",   "DEC1F0005" }
    };
int idx = (int) (uptr - dka_units);
(void) val; (void) desc;
if (idx < 0 || idx >= 6)
    return SCPE_IERR;
fprintf (st, "%s (target %u, S/N=%s)", dka_info[idx].model,
    dka_scsi_target[idx], dka_info[idx].serial);
return SCPE_OK;
}

static const char *dka_description (DEVICE *dptr)
{
(void) dptr;
return "QLogic ISP1020 Fast/Wide SCSI-2 PCI controller (1077:1020, PCI1 slot 8) with DEC RZ/RRD drives";
}

static MTAB dka_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "QLogic ISP1020 (1077:1020)", NULL,
      NULL, NULL, NULL, "Display SCSI host adapter model" },
    { MTAB_XTD|MTAB_VDV, 0, "PCI1 slot 8, S/N=QL10200800", NULL,
      NULL, NULL, NULL, "Display PCI location and controller serial" },
    { MTAB_XTD|MTAB_VUN, 0, "MODEL", NULL,
      NULL, &dka_show_unit_info, NULL, "Display SCSI drive model, target, and serial" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "FORMAT", "FORMAT={AUTO|SIMH|VHD|RAW|GZIP}",
      &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Set/Display disk format" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "CAPAC", "CAPAC=MB",
      &sim_disk_set_capac, &sim_disk_show_capac, NULL, "Set/Display capacity in MB" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "BOOTDEV", "BOOTDEV={AUTO|DKA0..DKA5}",
      &alpha_set_bootdev, &alpha_show_bootdev, NULL, "Set/Display SRM boot unit override" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "BOOTFILE", "BOOTFILE=<filename>",
      &alpha_set_bootfile, &alpha_show_bootfile, NULL, "Set/Display SRM boot filename" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "BOOTFLAGS", "BOOTFLAGS=<flags>",
      &alpha_set_bootflags, &alpha_show_bootflags, NULL, "Set/Display SRM boot flags" },
    { 0 }
    };

DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod,
    6, 16, 8, 1, 16, 8,
    NULL, NULL, &dka_reset,
    NULL, &dka_attach, &dka_detach,
    NULL, DEV_DISK, 0, NULL, NULL, NULL, NULL, &sim_disk_attach_help, NULL, &dka_description
    };

/* QLogic ISP1020 / ISP1040 PCI SCSI Controller (Bus 1, Slot 8, Target 4 = dka400) */
/* Miata maps SCSI targets 0..5 -> dka_units[1,2,3,4,0,5]; targets 3 & 4 are CD/DVD. */
static const int8 miata_tid_to_unit[8] = { 1, 2, 3, 4, 0, 5, -1, -1 };

static ALPHA_ISP_CTX miata_isp = {
    isp_cfg,
    dka_units,
    dka_blk_sz,
    20u,
    (1u << 4) | (1u << 3),
    miata_tid_to_unit,
    6u,
    "MIATA000",
    &cia_dev,
    CIA_DBG_ISP,
    { cia_dma_rd, cia_dma_wr, pyxis_set_pci_irq, NULL }
};

static void isp_eval_irq (void) { alpha_isp_eval_irq (&miata_isp); }
static uint32 isp_reg_rd (uint32 off, uint32 lnt) { return alpha_isp_reg_rd (&miata_isp, off, lnt); }
static void isp_reg_wr (uint32 off, uint32 val, uint32 lnt) { alpha_isp_reg_wr (&miata_isp, off, val, lnt); }

/* Intercept SRM Console Callbacks (CALL_PAL CSERVE 0x43 from CRB dispatcher
   at VA 0x100C8CBC) when DKA0 is attached to an OS disk/ISO image.
   At 0x100C8CBC, CRB has saved registers on stack R30 and placed the CCB
   opcode in R1 (0x02=PUTS, 0x10=OPEN, 0x11=CLOSE, 0x13=READ, 0x22=GET_ENV)
   with arguments in R17..R20, expecting return status in R0 and exit at
   0x100C8A78 (which restores R1..R23, pops 0x88 from R30, and returns). */

static t_uint64 srm_va_to_pa (t_uint64 va)
{
uint32 vpn, l1, l2, l3;
t_uint64 ptbr, pte1, pte2, pte3;
TLBENT *tlbp;

/* 1. 43-bit KSEG superpage (0xFFFFFC00_00000000 - 0xFFFFFDFF_FFFFFFFF) */
if (((va >> 41) & 0x7FFFFFULL) == 0x7FFFFEULL)
    return va & EV5_PA_MASK;

/* 2. Check DTLB first */
vpn = VA_GETVPN (va);
if ((tlbp = dtlb_lookup (vpn)) != NULL)
    return PHYS_ADDR (tlbp->pfn, va);

/* 3. Walk 3-level page table from PALTEMP[20] (VMS) or PALTEMP[12] (OSF/1) */
ptbr = ev5_paltemp[20] & ~((t_uint64) 0x1FFF);
if (ptbr == 0 || !ADDR_IS_MEM (ptbr))
    ptbr = (ev5_paltemp[12] << 13) & EV5_PA_MASK;
if (ptbr != 0 && ADDR_IS_MEM (ptbr)) {
    l1 = (uint32) ((va >> 33) & 0x3FF);
    l2 = (uint32) ((va >> 23) & 0x3FF);
    l3 = (uint32) ((va >> 13) & 0x3FF);
    pte1 = ReadPQ (ptbr + (l1 * 8));
    if (pte1 & 1) {
        pte2 = ReadPQ (((pte1 >> 32) << 13) + (l2 * 8));
        if (pte2 & 1) {
            pte3 = ReadPQ (((pte2 >> 32) << 13) + (l3 * 8));
            if (pte3 & 1)
                return (((pte3 >> 32) << 13) | (va & 0x1FFF)) & EV5_PA_MASK;
            }
        }
    }
return va & EV5_PA_MASK;
}

/* Relocate Miata/PWS 433au SRM bootstrap page tables & stack from PA
   0x700000..0x7B0000 to PA 0x3700000..0x37B0000 (PFN + 0x1800), and shrink
   HWRPB MEMDSC Cluster 0 from 0x3D3 pages (7.6MB) to 0xC0 pages (1.5MB).
   Why: OSF/1 (Digital UNIX / Tru64) and NetBSD/alpha link their KSEG kernels
   at 0xfffffc0000230000+ (PA 0x230000..0xC2A800+), which otherwise overwrites
   SRM's live bootstrap PTs/stack at 0x798000 before osfboot/boot finishes.
   (OpenVMS APB.EXE differs: it probes HWRPB at VA 0x10000000 and switches to
   PAL_VMS via SWPPAL rather than running under OSF/1 PALcode.) */
static void srm_reloc_boot_pt (void)
{
t_uint64 ptbr = ev5_paltemp[20] & ~((t_uint64) 0x1FFF);
t_uint64 off;

if (srm_boot_pt_relocated || ptbr != 0x798000ULL || MEMSIZE < 0x3800000ULL)
    return;
srm_boot_pt_relocated = TRUE;
for (off = 0x700000ULL; off < 0x7B0000ULL; off += 8) {
    t_uint64 v = ReadPQ (off);
    /* If this is inside the page table area (0x798000..0x7A8000) and looks like
       a valid PTE pointing to PFN 0x380..0x3D7 (PA 0x700000..0x7AF000), shift PFN by +0x1800 */
    if (off >= 0x798000ULL && off < 0x7A8000ULL && (v & 1)) {
        t_uint64 pfn = (v >> 32) & M32;
        if (pfn >= 0x380ULL && pfn < 0x3D8ULL)
            v = ((pfn + 0x1800ULL) << 32) | (v & M32);
        }
    WritePQ (off + 0x3000000ULL, v);
    }
ev5_paltemp[20] = (ev5_paltemp[20] & 0x1FFFULL) | 0x3798000ULL;
tlb_ia (TLB_CI | TLB_CD | TLB_CA);
/* Shrink HWRPB MEMDSC Cluster 0 (console reserved) and extend Cluster 1 (OS free)
   from PFN 0xC0 so Digital UNIX/Tru64/NetBSD have contiguous low memory. */
if ((ReadPQ (0x2610ULL) == 3ULL) && (ReadPQ (0x2620ULL) == 0x3D3ULL) &&
    (ReadPQ (0x2650ULL) == 0x3D3ULL)) {
    t_uint64 c1_end = (MEMSIZE >> 13) - 1ULL;
    t_uint64 c1_pages;
    if (c1_end < 0xFFFULL)
        c1_end = 0xFFFULL;
    c1_pages = c1_end - 0xC0ULL;
    if (c1_end > 0xFFFULL) {
        t_uint64 bm_pa = 0x100000ULL;
        t_uint64 bm_qwords = (c1_pages + 63ULL) >> 6;
        t_uint64 csum = 0;
        t_uint64 i;
        for (i = 0; i < 8192ULL; i += 8ULL)
            WritePQ ((c1_end << 13) + i, ReadPQ ((0xFFFULL << 13) + i));
        WritePQ (0x2688ULL, c1_end);
        for (i = 0; i < bm_qwords; i++) {
            t_uint64 bits = (i + 1ULL < bm_qwords) ? ~0ULL :
                ((c1_pages & 63ULL) ? ((1ULL << (c1_pages & 63ULL)) - 1ULL) : ~0ULL);
            WritePQ (bm_pa + (i << 3), bits);
            csum += bits;
            }
        WritePQ (0x2670ULL, bm_pa);
        WritePQ (0x2678ULL, csum);
        }
    WritePQ (0x2620ULL, 0xC0ULL);
    WritePQ (0x2650ULL, 0xC0ULL);
    WritePQ (0x2658ULL, c1_pages);
    WritePQ (0x2660ULL, c1_pages);
    }
}

/* Resolve an SRM OPEN device string ("SCSI <h> <slot> <ch> <tgt> ..." or "dkaN")
   back to a DKA unit index, falling back to the active boot unit. */
static int srm_match_open_uidx (const char *devstr, int def_uidx)
{
int hose = 0, slot = 0, ch = 0, tgt = -1;
int i;
if (devstr != NULL && devstr[0] != '\0') {
    if (sscanf (devstr, "SCSI %d %d %d %d", &hose, &slot, &ch, &tgt) == 4) {
        for (i = 0; i < 6; i++) {
            if ((int) dka_scsi_target[i] == tgt) {
                UNIT *u = &dka_units[i];
                if ((u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0)
                    return i;
                }
            }
        }
    else if (sscanf (devstr, "IDE %d %d %d %d", &hose, &slot, &ch, &tgt) == 4) {
        int uidx = (ch * 2) + tgt;
        if (uidx >= 0 && uidx < 4) {
            UNIT *u = alpha_ide_unit (uidx);
            if (u != NULL && (u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0)
                return 6 + uidx;
            }
        }
    else if ((devstr[0] == 'd' || devstr[0] == 'D') &&
             (devstr[1] == 'q' || devstr[1] == 'Q') &&
             (devstr[2] == 'a' || devstr[2] == 'A' || devstr[2] == 'b' || devstr[2] == 'B')) {
        int base = (devstr[2] == 'b' || devstr[2] == 'B') ? 2 : 0;
        int drv = atoi (devstr + 3);
        int uidx = base + ((drv >= 100) ? (drv / 100) : drv);
        if (uidx >= 0 && uidx < 4) {
            UNIT *u = alpha_ide_unit (uidx);
            if (u != NULL && (u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0)
                return 6 + uidx;
            }
        }
    else if ((devstr[0] == 'd' || devstr[0] == 'D') &&
             (devstr[1] == 'k' || devstr[1] == 'K') &&
             (devstr[2] == 'a' || devstr[2] == 'A')) {
        int unit_num = atoi (devstr + 3);
        int want_tgt = (unit_num >= 100) ? (unit_num / 100) : unit_num;
        for (i = 0; i < 6; i++) {
            if ((int) dka_scsi_target[i] == want_tgt) {
                UNIT *u = &dka_units[i];
                if ((u->flags & UNIT_DIS) == 0 && (u->flags & UNIT_ATT) != 0)
                    return i;
                }
            }
        }
    }
return def_uidx;
}

static void srm_ccb_return (void)
{
if ((PC == 0x100C8820ULL) || (PC == 0xFFFFFFFF800C8820ULL))
    PC = R[26] & ~3ULL;
else
    PC = (PC & ~0xFFFULL) | 0xA78ULL;
}

extern t_bool alpha_vga_console_graphics (void);
extern void alpha_vga_set_console_graphics (t_bool en);

t_bool srm_try_ccb (void)
{
uint32 ccb_op;
int boot_uidx = alpha_resolve_boot_uidx ();

if (boot_uidx < 0)
    return FALSE;
srm_reloc_boot_pt ();
if ((PC == 0x100C8820ULL) || (PC == 0xFFFFFFFF800C8820ULL))
    ccb_op = (uint32) (R[16] & M32);
else
    ccb_op = (uint32) (R[1] & M32);

sim_debug (CIA_DBG_CCB, &cia_dev, "ccb op=0x%X pc=0x%llX r17=0x%llX r18=0x%llX r19=0x%llX r20=0x%llX\n",
           ccb_op, (unsigned long long) PC,
           (unsigned long long) R[17], (unsigned long long) R[18],
           (unsigned long long) R[19], (unsigned long long) R[20]);

if (ccb_op == 0x02) {                                   /* CCB_PUTS */
    t_uint64 str_va = R[18];
    uint32 len = (uint32) (R[19] & M32);
    uint32 k;
    for (k = 0; k < len; k++) {
        uint8 ch = ReadPB (srm_va_to_pa (str_va + k));
        sim_putchar (ch);
        }
    R[0] = len;
    srm_ccb_return ();
    return TRUE;
    }
else if (ccb_op == 0x20 || ccb_op == 0x21 || ccb_op == 0x23) { /* SET_ENV / RESET_ENV / SAVE_ENV */
    if (ccb_op == 0x20) {
        uint32 env_id = (uint32) (R[17] & M32);
        t_uint64 buf_va = R[18];
        uint32 slen = (uint32) (R[19] & M32);
        char vbuf[64];
        uint32 k, cap = (uint32) (sizeof (vbuf) - 1u);
        if (slen == 0 || slen > cap) slen = cap;
        for (k = 0; k < slen; k++) {
            uint8 c = ReadPB (srm_va_to_pa (buf_va + k));
            if (c == 0) break;
            vbuf[k] = (char) c;
            }
        vbuf[k] = '\0';
        if (env_id == 0x05 || env_id == 0x06)
            strlcpy (alpha_boot_file, vbuf, sizeof (alpha_boot_file));
        else if (env_id == 0x07 || env_id == 0x08)
            strlcpy (alpha_boot_flags, vbuf, sizeof (alpha_boot_flags));
        else if (env_id == 0x12) {
            if (vbuf[0] == 'g' || vbuf[0] == 'G') alpha_vga_set_console_graphics (TRUE);
            else if (vbuf[0] == 's' || vbuf[0] == 'S') alpha_vga_set_console_graphics (FALSE);
            }
        }
    R[0] = 0;
    srm_ccb_return ();
    return TRUE;
    }
else if (ccb_op == 0x22) {                              /* CCB_GET_ENV */
    uint32 env_id = (uint32) (R[17] & M32);
    t_uint64 buf_va = R[18];
    uint32 maxlen = (uint32) (R[19] & M32);
    const char *val_str = NULL;

    /* Standard DEC SRM environment IDs used across OSF/1, NetBSD, and VMS bootloaders */
    switch (env_id) {
        case 0x01: val_str = "B"; break;                /* auto_action */
        case 0x02: val_str = (boot_uidx >= 6) ? ide_srm_dev[boot_uidx - 6] : dka_srm_dev[boot_uidx]; break;     /* boot_dev */
        case 0x03: val_str = (boot_uidx >= 6) ? ide_srm_dev[boot_uidx - 6] : dka_srm_dev[boot_uidx]; break;     /* bootdef_dev */
        case 0x04: val_str = (boot_uidx >= 6) ? ide_srm_booted[boot_uidx - 6] : dka_srm_booted[boot_uidx]; break;  /* booted_dev */
        case 0x05: val_str = alpha_boot_file; break;  /* boot_file */
        case 0x06: val_str = alpha_boot_file; break;  /* booted_file */
        case 0x07: val_str = alpha_boot_flags; break; /* boot_osflags */
        case 0x08: val_str = alpha_boot_flags; break; /* booted_osflags */
        case 0x09: val_str = "ON"; break;               /* boot_reset */
        case 0x0F: val_str = "0"; break;                /* tty_dev: CTB[0] index */
        case 0x12: val_str = (alpha_vga_console_graphics () || (ReadPQ (0x2438ULL) == 3ULL)) ? "graphics" : "serial"; break;
        default:
            R[0] = 0x8000000000000000ULL;
            srm_ccb_return ();
            return TRUE;
        }
    if (val_str != NULL) {
        uint32 slen = (uint32) strlen (val_str);
        uint32 clen = (slen < maxlen)? slen: maxlen;
        uint32 k;
        for (k = 0; k < clen; k++)
            WritePB (srm_va_to_pa (buf_va + k), (uint8) val_str[k]);
        if (clen < maxlen)
            WritePB (srm_va_to_pa (buf_va + clen), 0);
        R[0] = clen;
        srm_ccb_return ();
        return TRUE;
        }
    }
else if (ccb_op == 0x10) {                              /* CCB_OPEN */
    t_uint64 dev_va = R[17];
    uint32 dlen = (uint32) (R[18] & M32);
    char dbuf[64];
    uint32 k, cap = (uint32) (sizeof (dbuf) - 1u);
    int uidx, chan;
    if (dlen > cap) dlen = cap;
    for (k = 0; k < dlen; k++) {
        uint8 c = ReadPB (srm_va_to_pa (dev_va + k));
        if (c == 0) break;
        dbuf[k] = (char) c;
        }
    dbuf[k] = '\0';
    uidx = srm_match_open_uidx (dbuf, boot_uidx);
    chan = uidx + 1;
    srm_ccb_chans[chan] = srm_boot_unit (uidx);
    R[0] = (t_uint64) chan;
    PC = (PC & ~0xFFFULL) | 0xA78ULL;
    return TRUE;
    }
else if (ccb_op == 0x11) {                              /* CCB_CLOSE */
    uint32 chan = (uint32) (R[17] & M32);
    if (chan < 12u)
        srm_ccb_chans[chan] = NULL;
    R[0] = 0;                                           /* success */
    PC = (PC & ~0xFFFULL) | 0xA78ULL;
    return TRUE;
    }
else if (ccb_op == 0x13) {                              /* CCB_READ */
    uint32 chan = (uint32) (R[17] & M32);
    uint32 count = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    /* SRM Console Architecture mandates 512-byte LBNs for CCB READ even on 2048B CD-ROMs */
    t_offset byte_off = (t_offset) (((t_uint64) lbn) * 512ULL);
    UNIT *read_u = (chan < 12u && srm_ccb_chans[chan] != NULL) ? srm_ccb_chans[chan] : srm_boot_unit (boot_uidx);
    uint8 ccb_buf[8192];
    uint32 done = 0;

    while (done < count) {
        uint32 chunk = count - done;
        uint32 rd = 0;
        uint32 pos = 0;
        if (chunk > (uint32) sizeof (ccb_buf))
            chunk = (uint32) sizeof (ccb_buf);
        if (alpha_disk_read_bytes (read_u, byte_off + done, ccb_buf, chunk, &rd) != SCPE_OK) {
            R[0] = 0x8000000000000000ULL;
            PC = (PC & ~0xFFFULL) | 0xA78ULL;
            return TRUE;
            }
        if (rd < chunk)
            memset (ccb_buf + rd, 0, chunk - rd);
        while (pos < chunk) {
            t_uint64 va = buf_va + done + pos;
            t_uint64 pa = srm_va_to_pa (va);
            uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
            uint32 seg = ((chunk - pos) < p_rem) ? (chunk - pos) : p_rem;
            if (pos == 0 && done == 0)
                sim_debug (CIA_DBG_CCB, &cia_dev, "  ccb_read chan=%u lbn=%u cnt=%u va=0x%llX -> pa=0x%llX\n",
                           chan, lbn, count, (unsigned long long) buf_va, (unsigned long long) pa);
            if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                memcpy ((uint8 *) M + pa, ccb_buf + pos, seg);
                alpha_ifetch_invalidate_phys (pa, (t_uint64) seg);
#else
                uint32 k;
                for (k = 0; k < seg; k++) WritePB (pa + k, ccb_buf[pos + k]);
#endif
                }
            pos += seg;
            }
        done += chunk;
        }
    R[0] = count;
    PC = (PC & ~0xFFFULL) | 0xA78ULL;
    return TRUE;
    }
else if (ccb_op == 0x14) {                              /* CCB_WRITE */
    uint32 chan = (uint32) (R[17] & M32);
    uint32 count = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    t_offset byte_off = (t_offset) (((t_uint64) lbn) * 512ULL);
    UNIT *write_u = (chan < 12u && srm_ccb_chans[chan] != NULL) ? srm_ccb_chans[chan] : srm_boot_unit (boot_uidx);
    uint8 ccb_buf[8192];
    uint32 done = 0;

    while (done < count) {
        uint32 chunk = count - done;
        uint32 wr = 0;
        uint32 pos = 0;
        if (chunk > (uint32) sizeof (ccb_buf))
            chunk = (uint32) sizeof (ccb_buf);
        while (pos < chunk) {
            t_uint64 va = buf_va + done + pos;
            t_uint64 pa = srm_va_to_pa (va);
            uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
            uint32 seg = ((chunk - pos) < p_rem) ? (chunk - pos) : p_rem;
            if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                memcpy (ccb_buf + pos, (const uint8 *) M + pa, seg);
#else
                uint32 k;
                for (k = 0; k < seg; k++) ccb_buf[pos + k] = (uint8) ReadPB (pa + k);
#endif
                }
            else {
                memset (ccb_buf + pos, 0, seg);
                }
            pos += seg;
            }
        if (alpha_disk_write_bytes (write_u, byte_off + done, ccb_buf, chunk, &wr) != SCPE_OK) {
            R[0] = 0x8000000000000000ULL;
            PC = (PC & ~0xFFFULL) | 0xA78ULL;
            return TRUE;
            }
        done += chunk;
        }
    R[0] = count;
    PC = (PC & ~0xFFFULL) | 0xA78ULL;
    return TRUE;
    }

return FALSE;
}

t_bool alpha_miata_is_arc (void)
{
if (rom == NULL || (rom_unit.flags & UNIT_ATT) == 0)
    return FALSE;
if ((rom_get_l (0x00) == ALPHA_ROM_MAGIC0) &&
    (rom_get_l (0x04) == ALPHA_ROM_MAGIC1))
    return (rom_get_l (0x20) == 1u);
if ((rom_get_l (0x200) == ALPHA_ROM_MAGIC0) &&
    (rom_get_l (0x204) == ALPHA_ROM_MAGIC1))
    return (rom_get_l (0x220) == 1u);
return FALSE;
}
