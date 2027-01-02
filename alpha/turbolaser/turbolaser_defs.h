/* turbolaser_defs.h: DEC AlphaServer 8200 / 8400 (TurboLaser) Internal Definitions

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room hardware constants cited from:
   - [TL-TM]        AlphaServer 8200/8400 System Technical Manual (EK-T8030-TM)
   - [KN8AE-TM]     KN8AE CPU Module Technical Reference (EK-KN8AE-TM)
   - [DWLPB-TM]     DWLPA / DWLPB PCI Bus Adapter Technical Manual (EK-DWLPB-TM)
   - [NETBSD-ALPHA] NetBSD/alpha tlsbreg.h / gbusreg.h / dwlpxreg.h cross-reference
*/

#ifndef TURBOLASER_DEFS_H_
#define TURBOLASER_DEFS_H_      0

#include "alpha_defs.h"
#include "alpha_sys_defs.h"

/* ======================================================================
   1. TLSB (TurboLaser System Bus) 9-Slot Backplane Registers [TL-TM]
   ====================================================================== */

/* TLSB Node Assignments (AlphaServer 8400 9-slot chassis, nodes 0..8) */
#define TLSB_NODE_CPU0          0u                      /* Primary KN8AE EV5/EV56 CPU module */
#define TLSB_NODE_MEM_FIRST     4u                      /* MS7CC ECC DRAM modules: nodes 4..7 */
#define TLSB_NODE_MEM_LAST      7u
#define TLSB_NODE_KFTIA         8u                      /* KFTIA Integrated I/O Adapter */

/* TLSB Device Types (TLDEV<15:0>) [TL-TM] [NETBSD-ALPHA] */
#define TLDEV_DTYPE_NONE        0x0000u
#define TLDEV_DTYPE_KN8AE_S     0x8011u                 /* Single-CPU KN8AE EV5/EV56 (4 MB B-cache) [NETBSD-ALPHA] */
#define TLDEV_DTYPE_KN8AE_D     0x8014u                 /* Dual-CPU KN8AE EV5/EV56 (4 MB B-cache) [NETBSD-ALPHA] */
#define TLDEV_DTYPE_KFTHA       0x2000u                 /* KFTHA 4-hose High-Perf I/O Adapter */
#define TLDEV_DTYPE_KFTIA       0x2020u                 /* KFTIA Integrated I/O Adapter */
#define TLDEV_DTYPE_MS7CC       0x5000u                 /* MS7CC ECC DRAM Memory Module */

/* TLSB Node CSR Offsets (64-byte aligned within 4 MB node window) [TL-TM] */
#define TLSB_REG_TLDEV          0x0000u                 /* Device Type & Revision */
#define TLSB_REG_TLBER          0x0040u                 /* Bus Error Register (W1C) */
#define TLSB_REG_TLCNR          0x0080u                 /* Configuration / Size Register */
#define TLSB_REG_TLVID          0x00C0u                 /* Virtual ID Register */
#define TLSB_REG_TLESR0         0x0680u                 /* Error Syndrome Register 0 */
#define TLSB_REG_TLESR1         0x06C0u                 /* Error Syndrome Register 1 */
#define TLSB_REG_TLESR2         0x0700u                 /* Error Syndrome Register 2 */
#define TLSB_REG_TLESR3         0x0740u                 /* Error Syndrome Register 3 */
#define TLSB_REG_TLILID0        0x0A00u                 /* Interrupt Level ID 0 */
#define TLSB_REG_TLILID1        0x0A40u                 /* Interrupt Level ID 1 */
#define TLSB_REG_TLILID2        0x0A80u                 /* Interrupt Level ID 2 */
#define TLSB_REG_TLILID3        0x0AC0u                 /* Interrupt Level ID 3 */
#define TLSB_REG_TLCPUMASK      0x0B00u                 /* CPU Interrupt Target Mask */
#define TLSB_REG_TLINTMASK0     0x1100u                 /* CPU 0 Interrupt Mask (TLINTRMASK) */
#define TLSB_REG_TLINTMASK1     0x1140u                 /* CPU 1 Interrupt Mask */
#define TLSB_REG_TLINTRSUM0     0x1180u                 /* CPU 0 Interrupt Summary (TLINTRSUM) */
#define TLSB_REG_TLINTRSUM1     0x11C0u                 /* CPU 1 Interrupt Summary */
#define TLSB_REG_TLINTMASK2     0x1200u                 /* CPU 2 Interrupt Mask */
#define TLSB_REG_TLINTMASK3     0x1240u                 /* CPU 3 Interrupt Mask */
#define TLSB_REG_TLCPUID        0x1280u                 /* CPU / Node ID (WHAMI) */
#define TLSB_REG_TLIPIR         0x1300u                 /* Inter-Processor Interrupt Request */
#define TLSB_REG_TLMEMSIZE      0x1400u                 /* MS7CC Module Byte Capacity (64-bit) */

/* TLSB Interrupt Summary Bit Assignments (TLINTRSUM0 / TLINTMASK0) */
#define TLSB_IRQ_HOSE0          0u                      /* KFTIA/DWLPB Hose 0 PCI interrupt */
#define TLSB_IRQ_HOSE1          1u                      /* KFTIA/DWLPB Hose 1 PCI interrupt */
#define TLSB_IRQ_HOSE2          2u                      /* KFTIA/DWLPB Hose 2 PCI interrupt */
#define TLSB_IRQ_HOSE3          3u                      /* KFTIA/DWLPB Hose 3 PCI interrupt */
#define TLSB_IRQ_GBUS_UART      8u                      /* GBUS ttya/ttyb console UART */
#define TLSB_IRQ_IPI            12u                     /* Stage 5 SMP IPI doorbell */

/* ======================================================================
   2. GBUS Space (Primary KN8AE Node 0, Base 0xFF_9000_0000) [KN8AE-TM]
   ====================================================================== */

/* Real KN8AE GBUS architectural offsets relative to 0xFF_9000_0000 [TL-TM] [NETBSD-ALPHA] */
#define GBUS_FPROM0_REAL_OFF    0x00000000u
#define GBUS_FPROM1_REAL_OFF    0x04000000u
#define GBUS_DUART0_REAL_OFF    0x10000000u
#define GBUS_DUART1_REAL_OFF    0x11000000u
#define GBUS_RTC_REAL_OFF       0x20000000u             /* 0xFF_B000_0000 */
#define GBUS_WHAMI_REAL_OFF     0x30000000u             /* 0xFF_C000_0000 */
#define GBUS_LEDS_REAL_OFF      0x31000000u
#define GBUS_MISCR_REAL_OFF     0x34000000u
#define GBUS_MISCW_REAL_OFF     0x35000000u
#define GBUS_TLSBRST_REAL_OFF   0x36000000u
#define GBUS_SERNUM_REAL_OFF    0x37000000u
#define GBUS_TEST_REAL_OFF      0x38000000u

/* Compact SRM aliases relative to 0xFF_9000_0000 (EMU-PRIVATE / firmware compat) */
#define GBUS_FLASH_OFF          0x00000000u             /* 1 MB Flash ROM window */
#define GBUS_FLASH_SIZE         0x00100000u
#define GBUS_UART0_OFF          0x01000000u             /* ttya 16550A UART (64-byte stride) */
#define GBUS_UART1_OFF          0x01002000u             /* ttyb 16550A UART (64-byte stride) */
#define GBUS_CLOCK_OFF          0x02000000u             /* MC146818 TOY/RTC (64-byte stride) */
#define GBUS_WHAMI_OFF          0x03000000u             /* CPU WHAMI register */
#define GBUS_MISC_OFF           0x03000040u             /* GBUS misc status/control */
#define GBUS_SCM_OFF            0x04000000u             /* Clean-room SCM / OCP chassis telemetry */

/* SCM / OCP Telemetry Offsets relative to GBUS_SCM_OFF [TL-TM] */
#define SCM_REG_MODEL_ID        0x0000u                 /* 0x8400 (AS8400) or 0x8200 (AS8200) */
#define SCM_REG_PSU_STAT        0x0040u                 /* Bitmask of healthy PSUs (0x0F = 4/4) */
#define SCM_REG_FAN_STAT        0x0080u                 /* Bitmask of healthy fans (0x3F = 6/6) */
#define SCM_REG_TEMP_C          0x00C0u                 /* Cabinet inlet temperature (C, e.g. 29) */
#define SCM_REG_FAULT_LED       0x0100u                 /* Active fault LED bitmask (0 = OK) */
#define SCM_REG_OCP_TEXT        0x0140u                 /* 16-byte OCP LCD display string */

/* ======================================================================
   3. KFTIA / DWLPB PCI Hose Adapter Registers [DWLPB-TM]
      Each hose occupies 32 MB at DWLPB_BASE + (hose << 25):
        +0x0000000 .. +0x07FFFFF : Sparse PCI Memory (8 MB -> 256 KB window + HAE_MEM)
        +0x0800000 .. +0x0BFFFFF : Dense  PCI Memory (4 MB linear + HAE_MEM)
        +0x0C00000 .. +0x0FFFFFF : Sparse PCI I/O    (4 MB -> 128 KB PCI I/O ports)
        +0x1000000 .. +0x17FFFFF : Sparse PCI Config (8 MB -> 32 slots x 8 funcs x 256B)
        +0x1800000 .. +0x180FFFF : Dense  PCI I/O    (64 KB linear)
        +0x1810000 .. +0x18FFFFF : Dense  PCI Config (linear Type 0/1)
        +0x1900000 .. +0x19FFFFF : HPC CSRs + 128 KB On-Board Scatter-Gather SRAM
   ====================================================================== */

#define DWLPB_SPARSE_MEM_OFF    0x00000000u
#define DWLPB_SPARSE_MEM_END    0x00800000u
#define DWLPB_DENSE_MEM_OFF     0x00800000u
#define DWLPB_DENSE_MEM_END     0x00C00000u
#define DWLPB_SPARSE_IO_OFF     0x00C00000u
#define DWLPB_SPARSE_IO_END     0x01000000u
#define DWLPB_SPARSE_CFG_OFF    0x01000000u
#define DWLPB_SPARSE_CFG_END    0x01800000u
#define DWLPB_DENSE_IO_OFF      0x01800000u
#define DWLPB_DENSE_IO_END      0x01810000u
#define DWLPB_DENSE_CFG_OFF     0x01810000u
#define DWLPB_DENSE_CFG_END     0x01900000u
#define DWLPB_HPC_CSR_OFF       0x01900000u
#define DWLPB_HPC_CSR_END       0x01A00000u

/* DWLPB HPC CSR Offsets relative to DWLPB_HPC_CSR_OFF [DWLPB-TM] */
#define PCIA_PRESENT            0x0000u                 /* Adapter & HPC presence / rev */
#define PCIA_CTL                0x0040u                 /* Control (bit 0 = T1CYC, bit 1 = SG_EN) */
#define PCIA_ERR                0x0080u                 /* Error status (W1C) */
#define PCIA_IMASK              0x00C0u                 /* PCI Interrupt Enable Mask */
#define PCIA_IRR                0x0100u                 /* PCI Interrupt Request Register */
#define PCIA_EOI                0x0140u                 /* PCI End-Of-Interrupt (W1C + re-eval) */
#define PCIA_HAE_MEM            0x0180u                 /* High Address Extension for PCI Mem */
#define PCIA_DEV_PRESENT        0x01C0u                 /* Live bitmask of populated PCI slots */
#define PCIA_IACK               0x0200u                 /* PCI Interrupt Acknowledge vector */

/* DWLPB DMA Window Registers (4 windows: w = 0..3, stride 0x100 from +0x0400) */
#define PCIA_WIN_BASE           0x0400u
#define PCIA_WIN_STRIDE         0x0100u
#define PCIA_WBASE(w)           (PCIA_WIN_BASE + ((w) * PCIA_WIN_STRIDE) + 0x00u)
#define PCIA_WMASK(w)           (PCIA_WIN_BASE + ((w) * PCIA_WIN_STRIDE) + 0x40u)
#define PCIA_TBASE(w)           (PCIA_WIN_BASE + ((w) * PCIA_WIN_STRIDE) + 0x80u)

/* Real DWLPX WBASE bits [DWLPB-TM] [NETBSD-ALPHA] */
#define PCIA_WBASE_SG           0x00000001u             /* Scatter-Gather Mode (bit 0) */
#define PCIA_WBASE_EN           0x00000002u             /* Window Enable (bit 1) */
#define PCIA_CTL_T1CYC          0x00000001u             /* PCI Type 1 Config Cycle Enable */
#define PCIA_ERR_PCINXM         0x00000002u             /* PCI Non-Existent Memory / DMA error */
#define PCIA_ERR_ALLERR         0x0000FFFFu

/* Real DWLPX Native HPC CSR Offsets (within 0xC3_8000_0000, stride 0x200000/HPC) */
#define DWLPX_HPC_STRIDE        0x00200000u
#define DWLPX_REG_CTL           0x0000u
#define DWLPX_REG_MRETRY        0x0080u
#define DWLPX_REG_GPR           0x0100u
#define DWLPX_REG_ERR           0x0180u
#define DWLPX_REG_FADR          0x0200u
#define DWLPX_REG_IMASK         0x0280u
#define DWLPX_REG_DIAG          0x0300u
#define DWLPX_REG_IPEND         0x0380u
#define DWLPX_REG_IPROG         0x0400u
#define DWLPX_REG_WMASK_A       0x0480u
#define DWLPX_REG_WBASE_A       0x0500u
#define DWLPX_REG_TBASE_A       0x0580u
#define DWLPX_REG_WMASK_B       0x0600u
#define DWLPX_REG_WBASE_B       0x0680u
#define DWLPX_REG_TBASE_B       0x0700u
#define DWLPX_REG_WMASK_C       0x0780u
#define DWLPX_REG_WBASE_C       0x0800u
#define DWLPX_REG_TBASE_C       0x0880u
#define DWLPX_REG_ERRVEC        0x0900u
#define DWLPX_REG_DEVVEC_BASE   0x1000u
#define DWLPX_REG_DEVVEC_END    0x1800u
#define DWLPX_REG_SCYCLE        0x2000u
#define DWLPX_REG_IACK          0x2080u
#define DWLPX_SHARED_PRESENT    0x80800000u
#define DWLPX_SHARED_TBIT       0x80A00000u
#define DWLPX_SHARED_MCTL       0x80C00000u

/* DWLPB On-Board 128 KB Scatter-Gather Page Table SRAM (16384 x 8B PTEs) [DWLPB-TM] */
#define DWLPB_SG_SRAM_OFF       0x00008000u
#define DWLPB_SG_SRAM_ENTRIES   16384u
#define DWLPB_SG_SRAM_SIZE      (DWLPB_SG_SRAM_ENTRIES * 8u)
#define DWLPB_SG_SRAM_END       (DWLPB_SG_SRAM_OFF + DWLPB_SG_SRAM_SIZE)

/* Default PCI Hose 0 Slot & IRQ Map: irq_id = (hpc * 16) + (subslot * 4) + pin_idx */
#define TL_SLOT_ISP             1u                      /* QLogic ISP1020 (KZPSA/KZPBA) */
#define TL_SLOT_TULIP0          2u                      /* DEC 21143 Fast Ethernet (DE500) */
#define TL_SLOT_SYM             3u                      /* Symbios 53C875 Wide UltraSCSI (KZPCA) */
#define TL_SLOT_MSER            5u                      /* Optional OX16PCI954 4-port serial (HPC1 subslot 1) */

#define TL_IRQ_ISP              4u                      /* HPC0 subslot 1 INTA# */
#define TL_IRQ_TULIP0           8u                      /* HPC0 subslot 2 INTA# */
#define TL_IRQ_SYM              12u                     /* HPC0 subslot 3 INTA# */
#define TL_IRQ_MSER             20u                     /* HPC1 subslot 1 INTA# (16 + 4) */

/* ======================================================================
   4. Inter-Module Prototypes inside alpha/turbolaser/
   ====================================================================== */

/* turbolaser_tlsb.c */
extern DEVICE tlsb_dev;
void   turbolaser_tlsb_set_irq (uint32 tlsb_irq_bit, t_bool active);
t_bool turbolaser_tlsb_read (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool turbolaser_tlsb_write (t_uint64 pa, t_uint64 dat, uint32 lnt);
t_bool turbolaser_rom_read (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool turbolaser_rom_write (t_uint64 pa, t_uint64 dat, uint32 lnt);
t_bool turbolaser_is_8200 (void);

/* turbolaser_gbus.c */
extern DEVICE gbus_dev;
extern DEVICE rtc_dev;
extern DEVICE tti_dev;
extern DEVICE rom_dev;
t_bool turbolaser_gbus_read (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool turbolaser_gbus_write (t_uint64 pa, t_uint64 dat, uint32 lnt);
uint8  turbolaser_gbus_com_rd (uint32 ch, uint32 reg);
void   turbolaser_gbus_com_wr (uint32 ch, uint32 reg, uint8 val);

/* turbolaser_dwlpb.c */
extern DEVICE dwlpb_dev;
extern DEVICE dka_dev;
extern DEVICE sym_dev;
extern DEVICE symt_dev;
extern UNIT   dka_units[];
t_bool turbolaser_dwlpb_read (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool turbolaser_dwlpb_write (t_uint64 pa, t_uint64 dat, uint32 lnt);
t_bool turbolaser_dwlpx_read (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool turbolaser_dwlpx_write (t_uint64 pa, t_uint64 dat, uint32 lnt);
void   turbolaser_dwlpb_set_irq (uint32 hose, uint32 irq_bit, t_bool active);
t_bool turbolaser_dwlpb_dma_trans (uint32 hose, uint32 pci_addr, t_uint64 *phys_addr);
t_bool turbolaser_sym_read_bytes (uint32 tid, t_offset byte_off, uint8 *buf, uint32 len, uint32 *bytes_read);
t_bool turbolaser_sym_write_bytes (uint32 tid, t_offset byte_off, const uint8 *buf, uint32 len, uint32 *bytes_written);

#endif /* TURBOLASER_DEFS_H_ */
