/* kn05_defs.h: DECsystem 5900/260 (KN05 / 3MAX+) board definitions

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
     [TCHW]      TURBOchannel Hardware Specification (EK-369AA-OD-006)
     [KN05SYS]   DECstation/DECsystem 5000/240 & 5900 Manuals (EK-PM38C-MG-002,
                 EK-D590A-SM): Slot 0-3 physical map & IOASIC SSR/SIR bitmasks
     [NETBSD]    NetBSD 10.x/11.x pmax (kn03.h, kn05.h, ioasicreg.h) - factual
                 register/bitmask verification only; no code copied
     [LINUX-DEC] Linux 6.x DECstation (ioasic_addrs.h, kn03.h) - factual
                 register/bitmask verification only; no GPL code copied
*/

#ifndef _KN05_DEFS_H_
#define _KN05_DEFS_H_ 0

#include "mips_defs.h"

#define KN05_ROM_SIZE   (256u * 1024u)

/* Physical address map */
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
#define KN05_PHYS_TC0   0x10000000ULL
#define KN05_PHYS_TC1   0x14000000ULL
#define KN05_PHYS_TC2   0x18000000ULL
#define KN05_PHYS_ROM0  0x1C000000ULL
#define KN05_PHYS_IOASIC 0x1C040000ULL
#define KN05_PHYS_ESAR  0x1C080000ULL
#define KN05_PHYS_LANCE 0x1C0C0000ULL
#define KN05_PHYS_SCC0  0x1C100000ULL
#define KN05_PHYS_SCC1  0x1C180000ULL
#define KN05_PHYS_RTC   0x1C200000ULL
#define KN05_PHYS_ISDN  0x1C240000ULL
#define KN05_PHYS_DTOP  0x1C280000ULL
#define KN05_PHYS_FLOPPY 0x1C2C0000ULL
#define KN05_PHYS_SCSI  0x1C300000ULL
#define KN05_PHYS_ROM1  0x1FC00000ULL
#define KN05_PHYS_MCR   0x0C000000ULL
#define KN05_PHYS_ERRADR 0x0C800000ULL
#define KN05_PHYS_CHKSYN 0x0CC00000ULL
#define KN05_PHYS_ERRSTAT 0x0CE00000ULL
#define KN05_PHYS_MBCSR 0x1FF00000ULL
#define KN05_PHYS_MBINT 0x1FF80000ULL
#define IOASIC_CPU_IRQ  CAUSE_IP5
#else
#define KN05_PHYS_TC0   0x1E000000ULL
#define KN05_PHYS_TC1   0x1E800000ULL
#define KN05_PHYS_TC2   0x1F000000ULL
#define KN05_PHYS_ROM0  0x1F800000ULL
#define KN05_PHYS_IOASIC 0x1F840000ULL
#define KN05_PHYS_ESAR  0x1F880000ULL
#define KN05_PHYS_LANCE 0x1F8C0000ULL
#define KN05_PHYS_SCC0  0x1F900000ULL
#define KN05_PHYS_SCC1  0x1F980000ULL
#define KN05_PHYS_RTC   0x1FA00000ULL
#define KN05_PHYS_SCSI  0x1FB00000ULL
#define KN05_PHYS_ROM1  0x1FC00000ULL
#define KN05_PHYS_MCR   0x1FD00000ULL
#define KN05_PHYS_ERRADR 0x1FD80000ULL
#define KN05_PHYS_CHKSYN 0x1FE00000ULL
#define KN05_PHYS_ERRSTAT 0x1FE80000ULL
#define KN05_PHYS_MBCSR 0x1FF00000ULL
#define KN05_PHYS_MBINT 0x1FF80000ULL
#define IOASIC_CPU_IRQ  CAUSE_IP2
#endif
#define IO_INR_RTC      (1u << 5)

extern DEVICE rom_dev;
extern DEVICE ioasic_dev;
extern DEVICE rtc_dev;
extern DEVICE scc0_dev;
extern DEVICE scc1_dev;
extern DEVICE rz_dev;

/* IOASIC SSR (CSR) bits */
#define IO_SSR_SCC0_TX_DMA_EN   (1u << 31)
#define IO_SSR_SCC0_RX_DMA_EN   (1u << 30)
#define IO_SSR_SCC1_TX_DMA_EN   (1u << 29)
#define IO_SSR_SCC1_RX_DMA_EN   (1u << 28)
#define IO_SSR_LANCE_DMA_EN     (1u << 16)
#define IO_SSR_SCSI_DMA_EN      (1u << 17)
#define IO_SSR_SCSI_DMA_DIR     (1u << 18)

/* IOASIC SIR (INTR) bits */
#define IO_INR_T1_PAGE_END      (1u << 31)
#define IO_INR_R1_HALF_PAGE     (1u << 29)
#define IO_INR_T2_PAGE_END      (1u << 27)
#define IO_INR_R2_HALF_PAGE     (1u << 25)
#define IO_INR_SCSI_DMA_OVRUN   (1u << 19)
#define IO_INR_SCSI_DMA_PTR_LD  (1u << 18)
#define IO_INR_SCSI_DMA_MEM_RD  (1u << 17)
#define IO_INR_LANCE_READ_E     (1u << 16)
#define IO_INR_SCSI             (1u << 9)
#define IO_INR_LANCE            (1u << 8)
#define IO_INR_SCC1             (1u << 7)
#define IO_INR_SCC0             (1u << 6)

uint32 mips_scc_read(uint32 chip, uint32 offset);
void mips_scc_write(uint32 chip, uint32 offset, uint32 data);
uint32 mips_rtc_read(uint32 offset);
void mips_rtc_write(uint32 offset, uint32 data);
uint32 mips_asc_read(uint32 offset);
void mips_asc_write(uint32 offset, uint32 data);

void ioasic_irq_set(uint32 bit);
void ioasic_irq_clr(uint32 bit);
t_bool ioasic_scsi_dma_enabled(void);
t_bool ioasic_scsi_dma_is_read(void);
uint32 ioasic_scsi_dma_page_rem(void);
t_bool ioasic_scsi_dma_ptr_ld_pending(void);
void ioasic_scsi_dma_to_mem(const uint8 *buf, uint32 len, uint8 *odd_byte, t_bool *has_odd);
void ioasic_scsi_dma_from_mem(uint8 *buf, uint32 len);
t_bool ioasic_scc1_rx_dma_put(uint8 ch);
t_uint64 ioasic_lance_dmaptr_pa(void);
void kn05_ram_read_bytes(t_uint64 pa, uint8 *buf, uint32 len);
void kn05_ram_write_bytes(t_uint64 pa, const uint8 *buf, uint32 len);
uint32 mips_lance_read(uint32 offset);
void mips_lance_write(uint32 offset, uint32 data);
t_bool mips_tc_read(uint32 slot, uint32 off, uint32 width, uint32 *val);
t_bool mips_tc_write(uint32 slot, uint32 off, uint32 width, uint32 data);

#endif /* _KN05_DEFS_H_ */
