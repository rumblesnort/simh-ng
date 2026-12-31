/* alpha_system_defs.h: Alpha system definitions file

   Copyright (c) 2003-2006, Robert M Supnik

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

   Respectfully dedicated to the great people of the Alpha chip, systems, and
   software development projects; and to the memory of Peter Conklin, of the
   Alpha Program Office.

   This is a STUB!
*/

#ifndef ALPHA_SYS_DEFS_H_
#define ALPHA_SYS_DEFS_H_      0

#define PA_SIZE                 40                       /* PA size (EV5) */
#define PA_MASK                 0x000000FFFFFFFFFF

/* 21172 CIA / 21174 Pyxis 40-bit Physical I/O Map */

#define CIA_BASE                0x0000008000000000      /* CIA/Pyxis IO base */
#define CIA_END                 0x0000008C00000000      /* end of CIA/BWX IO */

/* Sparse & Dense PCI Memory, I/O, and Config windows */

#define CIA_SPARSE_MEM0_BASE    0x0000008000000000      /* Sparse Mem Reg 1 (512MB) [CIAHRM] */
#define CIA_SPARSE_MEM0_END     0x0000008400000000
#define CIA_SPARSE_MEM1_BASE    0x0000008400000000      /* Sparse Mem Reg 2 (128MB) [CIAHRM] */
#define CIA_SPARSE_MEM1_END     0x0000008500000000
#define CIA_SPARSE_MEM2_BASE    0x0000008500000000      /* Sparse Mem Reg 3 (64MB)  [CIAHRM] */
#define CIA_SPARSE_MEM2_END     0x0000008580000000
#define CIA_SPARSE_IO_A_BASE    0x0000008580000000      /* Sparse IO Reg A (32MB) */
#define CIA_SPARSE_IO_A_END     0x00000085C0000000
#define CIA_SPARSE_IO_B_BASE    0x00000085C0000000      /* Sparse IO Reg B (32MB) */
#define CIA_SPARSE_IO_B_END     0x0000008600000000
#define CIA_DENSE_MEM_BASE      0x0000008600000000      /* Dense PCI Mem (4GB) */
#define CIA_DENSE_MEM_END       0x0000008700000000
#define CIA_SPARSE_CFG_BASE     0x0000008700000000      /* Sparse PCI Config */
#define CIA_SPARSE_CFG_END      0x0000008720000000
#define CIA_PCI_IACK_BASE       0x0000008720000000      /* PCI IACK / Special */
#define CIA_PCI_IACK_END        0x0000008740000000

/* CIA / Pyxis Internal CSR Spaces */

#define CIA_CSR_BASE            0x0000008740000000      /* General & Error CSRs */
#define CIA_CSR_END             0x0000008750000000
#define CIA_MCR_BASE            0x0000008750000000      /* Memory Controller CSRs */
#define CIA_MCR_END             0x0000008760000000
#define CIA_WIN_BASE            0x0000008760000000      /* PCI DMA Windows & SG TLB */
#define CIA_WIN_END             0x0000008770000000
#define CIA_FLASH_BASE          0x0000008780000000      /* Tigbus / Flash ROM window */
#define CIA_FLASH_END           0x00000087A0000000
#define PYXIS_INT_BASE          0x00000087A0000000      /* Pyxis Interrupt CSRs */
#define PYXIS_INT_END           0x00000087B0000000

/* EV56 BWX Linear PCI Spaces (Pyxis / CIA-2) */

#define CIA_BWX_MEM_BASE        0x0000008800000000      /* BWX PCI Mem (4GB) */
#define CIA_BWX_MEM_END         0x0000008900000000
#define CIA_BWX_IO_BASE         0x0000008900000000      /* BWX PCI IO */
#define CIA_BWX_IO_END          0x0000008A00000000
#define CIA_BWX_CFG0_BASE       0x0000008A00000000      /* BWX PCI Config Type 0 */
#define CIA_BWX_CFG0_END        0x0000008B00000000
#define CIA_BWX_CFG1_BASE       0x0000008B00000000      /* BWX PCI Config Type 1 */
#define CIA_BWX_CFG1_END        0x0000008C00000000

/* CIA General & Error CSR Offsets (from 0x87_4000_0000) */

#define CIA_CSR_REV             0x0080                  /* CIA Revision */
#define CIA_CSR_PCI_LAT         0x00C0                  /* PCI Latency */
#define CIA_CSR_CTRL            0x0100                  /* CIA Control */
#define CIA_CSR_CNFG            0x0140                  /* CIA Config */
#define CIA_CSR_HAE_MEM         0x0400                  /* HAE Memory */
#define CIA_CSR_HAE_IO          0x0440                  /* HAE I/O */
#define CIA_CSR_CFG             0x0480                  /* PCI Config Type */
#define CIA_CSR_CACK_EN         0x0600                  /* CACK Enable */
#define CIA_CSR_DIAG            0x2000                  /* Diagnostic Control */
#define CIA_CSR_DIAG_CHECK      0x3000                  /* Diagnostic Check */
#define CIA_CSR_PERF_MON        0x4000                  /* Perf Monitor */
#define CIA_CSR_PERF_CTL        0x4040                  /* Perf Control */
#define CIA_CSR_CPU_ERR0        0x8000                  /* CPU Error 0 */
#define CIA_CSR_CPU_ERR1        0x8040                  /* CPU Error 1 */
#define CIA_CSR_ERR             0x8200                  /* CIA Error (W1C) */
#define CIA_CSR_STAT            0x8240                  /* CIA Status (W1C) */
#define CIA_CSR_ERR_MASK        0x8280                  /* CIA Error Mask */
#define CIA_CSR_SYN             0x8300                  /* ECC Syndrome */
#define CIA_CSR_MEM_ERR0        0x8400                  /* Mem Error 0 */
#define CIA_CSR_MEM_ERR1        0x8440                  /* Mem Error 1 */
#define CIA_CSR_PCI_ERR0        0x8800                  /* PCI Error 0 */
#define CIA_CSR_PCI_ERR1        0x8840                  /* PCI Error 1 */
#define CIA_CSR_PCI_ERR2        0x8880                  /* PCI Error 2 */

/* CIA_ERR bits */

#define CIA_ERR_COR_ERR         (1u << 0)               /* Corrected ECC err */
#define CIA_ERR_UN_COR_ERR      (1u << 1)               /* Uncorrected ECC err */
#define CIA_ERR_CPU_PE          (1u << 2)               /* CPU bus parity err */
#define CIA_ERR_MEM_NEM         (1u << 3)               /* Nonexistent memory */
#define CIA_ERR_PCI_SERR        (1u << 4)               /* PCI SERR# */
#define CIA_ERR_PERR            (1u << 5)               /* PCI PERR# */
#define CIA_ERR_PCI_ADDR_PE     (1u << 6)               /* PCI addr parity */
#define CIA_ERR_RCVD_MAS_ABT    (1u << 7)               /* PCI Master Abort */
#define CIA_ERR_RCVD_TAR_ABT    (1u << 8)               /* PCI Target Abort */
#define CIA_ERR_PA_PTE_INV      (1u << 9)               /* Invalid SG PTE */
#define CIA_ERR_FROM_WRT_ERR    (1u << 10)              /* Flash ROM write err */
#define CIA_ERR_IOA_TIMEOUT     (1u << 11)              /* I/O timeout */
#define CIA_ERR_VALID           (1u << 31)              /* Error valid */

/* CIA_CNFG bits */

#define CIA_CNFG_BWEN           0x00000001u             /* BWX I/O enable */
#define CIA_CNFG_MWEN           0x00000010u             /* Monster Window enb */
#define CIA_CNFG_DWEN           0x00000020u             /* DAC Window enable */
#define CIA_CNFG_WEN            0x00000100u             /* Wait enable */

/* CIA Memory Controller Offsets (from 0x87_5000_0000) */

#define CIA_MCR_MCR             0x0000                  /* Memory Config */
#define CIA_MCR_MBA0            0x0600                  /* Bank 0 Base Addr */
#define CIA_MCR_MBA_STRIDE      0x0080                  /* Stride between MBAs */
#define CIA_MCR_MBM0            0x0A00                  /* Bank 0 Mask */

/* CIA PCI DMA Window Offsets (from 0x87_6000_0000) */

#define CIA_WIN_TBIA            0x0100                  /* SG TLB Invalidate */
#define CIA_WIN_W0_BASE         0x0400                  /* Window 0 Base */
#define CIA_WIN_W0_MASK         0x0440                  /* Window 0 Mask */
#define CIA_WIN_T0_BASE         0x0480                  /* Window 0 Trans Base */
#define CIA_WIN_W1_BASE         0x0500                  /* Window 1 Base */
#define CIA_WIN_W1_MASK         0x0540                  /* Window 1 Mask */
#define CIA_WIN_T1_BASE         0x0580                  /* Window 1 Trans Base */
#define CIA_WIN_W2_BASE         0x0600                  /* Window 2 Base */
#define CIA_WIN_W2_MASK         0x0640                  /* Window 2 Mask */
#define CIA_WIN_T2_BASE         0x0680                  /* Window 2 Trans Base */
#define CIA_WIN_W3_BASE         0x0700                  /* Window 3 Base */
#define CIA_WIN_W3_MASK         0x0740                  /* Window 3 Mask */
#define CIA_WIN_T3_BASE         0x0780                  /* Window 3 Trans Base */
#define CIA_WIN_W_DAC           0x0800                  /* Window 3 DAC Base */

#define CIA_WBASE_W_EN          0x00000001u             /* Window Enable */
#define CIA_WBASE_SG_EN         0x00000002u             /* Scatter-Gather Enb */
#define CIA_WBASE_MEMCS_EN      0x00000004u             /* Mem CS Enable */
#define CIA_WBASE_DAC_EN        0x00000008u             /* DAC Enable */
#define CIA_WBASE_ADDR_MASK     0xFFF00000u             /* Base <31:20> */
#define CIA_WMASK_ADDR_MASK     0xFFF00000u             /* Mask <31:20> */

/* Pyxis Interrupt Controller Offsets (from 0x87_A000_0000) */

#define PYXIS_INT_REQ           0x0000                  /* Interrupt Request */
#define PYXIS_INT_MASK          0x0040                  /* Interrupt Mask */
#define PYXIS_INT_HILO          0x00C0                  /* High/Low select */
#define PYXIS_INT_ROUTE         0x0140                  /* Interrupt Route */
#define PYXIS_GPO               0x0180                  /* General Purpose Out */
#define PYXIS_INT_CNFG          0x01C0                  /* Interrupt Config */
#define PYXIS_RT_COUNT          0x0200                  /* Real-Time Counter */
#define PYXIS_INT_TIME          0x0240                  /* Interrupt Timer */
#define PYXIS_IIC_CTRL          0x02C0                  /* I2C Bus Control */

/* Boot ROM base */

#define ROMBASE                 0x000000FFFC000000
#define ROMSIZE                 0x0000000004000000

/* PCI / ISA Bus and DMA Helper Prototypes */

uint32 pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt);
void pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt);
uint32 pci_io_rd (uint32 port, uint32 lnt);
void pci_io_wr (uint32 port, uint32 val, uint32 lnt);
uint32 pci_mem_rd (uint32 addr, uint32 lnt);
void pci_mem_wr (uint32 addr, uint32 val, uint32 lnt);
t_bool cia_dma_trans (uint32 pci_addr, t_uint64 *phys_addr);
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len);
t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len);
extern t_uint64 pyxis_int_mask;
void pyxis_set_irq (uint32 bit, t_bool active);
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit);
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);

/* DEC 21143 Tulip PCI NIC Hooks */

uint32 tu_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
void tu_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
uint32 tu_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void tu_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 tu_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
void tu_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
void tu_reset_all (void);

/* Era Peripherals (SCSI Tape, FDC+DMA, CMD646 IDE, ESS1888 Audio, i8042 PS/2, PCI VGA) */

void tz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                   uint32 (*dma_xfer)(const uint8 *, uint8 *, uint32, t_bool),
                   void (*status_cb)(uint32, uint16, uint16, uint16, uint32),
                   uint8 *sense_buf);
uint32 fdc_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void fdc_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 dma8237_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void dma8237_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 ide_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
void ide_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
uint32 ide_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void ide_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern DEVICE ide_dev;
UNIT *alpha_ide_unit (int idx);
uint32 sb_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void sb_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 kbd_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void kbd_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 vga_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
void vga_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
uint32 vga_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void vga_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 vga_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
void vga_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
t_bool alpha_vga_enabled (void);
void isa_set_irq_ext (uint32 irq, t_bool active);
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi);

/* StorageWorks HSZ40/HSZ50 & KZPAC-CB (Mylex DAC960PD/PU) */
uint32 kz_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
void kz_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
uint32 kz_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void kz_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 kz_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
void kz_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
t_bool hsz_is_enabled (void);
void hsz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                    uint32 (*dma_xfer)(const uint8 *, uint8 *, uint32, t_bool),
                    void (*status_cb)(uint32, uint16, uint16, uint16, uint32),
                    uint8 *sense_out);

/* Alpha Disk Support (sim_disk: AUTO/SIMH/RAW/VHD + GZIP) */

#include "sim_disk.h"

#define ADK_V_GZIP              (DKUF_V_UF + 0)
#define ADK_GZIP                (1u << ADK_V_GZIP)

t_stat alpha_disk_set_fmt (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat alpha_disk_show_fmt (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat alpha_disk_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat alpha_disk_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
void   alpha_disk_get_preset (const UNIT *uptr, t_bool is_cd,
                              const char **vendor_out,
                              const char **product_out,
                              const char **rev_out);
void   alpha_disk_preset_serial (const UNIT *uptr, t_bool is_cd, uint32 bus_id,
                                 uint32 unit_id, char out_serial[16]);
t_stat alpha_disk_attach (UNIT *uptr, CONST char *cptr, uint32 sector_size);
t_stat alpha_disk_detach (UNIT *uptr);
t_offset alpha_disk_size (UNIT *uptr);
void alpha_disk_flush (UNIT *uptr);
t_stat alpha_disk_read_bytes (UNIT *uptr, t_offset offset, uint8 *buf, uint32 len, uint32 *bytes_read);
t_stat alpha_disk_write_bytes (UNIT *uptr, t_offset offset, const uint8 *buf, uint32 len, uint32 *bytes_written);

#endif

