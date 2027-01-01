/* sparc_psycho.h: Shared Sun Psycho (108e:8000) UPA-to-PCI bridge core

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
     [PSYCHO] UltraSPARC-IIi / UPA-to-PCI (Psycho / STP2223) Programmer's Reference
     [E450SM] Sun Enterprise 450 Server Service Manual (Part No. 805-0430-11)
     [US12]   UltraSPARC User's Manual (Part No. 802-7220-02)
     [IEEE1275] IEEE Std 1275-1994 PCI Bus Binding
*/

#ifndef _SPARC_PSYCHO_H_
#define _SPARC_PSYCHO_H_ 0

#include "sparc_defs.h"

#define PSYCHO_MAX_CONTROLLERS  3u
#define PSYCHO_MID_0            0x1Fu
#define PSYCHO_MID_1            0x04u
#define PSYCHO_MID_2            0x06u

#define PSYCHO_PCI_VID_SUN      0x108Eu
#define PSYCHO_PCI_DID_PSYCHO   0x8000u

/* [PSYCHO] Standard register block offsets relative to PBM control base */
#define PSYCHO_REG_CTRL         0x0010u
#define PSYCHO_REG_IOMMU_CTRL   0x0200u
#define PSYCHO_REG_IOMMU_TSB    0x0208u
#define PSYCHO_REG_IOMMU_FLUSH  0x0210u
#define PSYCHO_REG_STC_FLUSH    0x0218u
#define PSYCHO_REG_PBMA_STC_FLUSH 0x2808u
#define PSYCHO_REG_PBMA_STC_SYNC  0x2810u
#define PSYCHO_REG_PBMB_STC_FLUSH 0x4808u
#define PSYCHO_REG_PBMB_STC_SYNC  0x4810u
#define PSYCHO_IOMMU_TLB_SIZE   16u
#define PSYCHO_IOMMU_TLB_MASK   (PSYCHO_IOMMU_TLB_SIZE - 1u)
#define PSYCHO_REG_PCI_IMR_BASE 0x0C00u
#define PSYCHO_REG_PCI_IMR_END  0x0E00u
#define PSYCHO_REG_OBIO_IMR_BASE 0x1000u
#define PSYCHO_REG_OBIO_IMR_END  0x1100u
#define PSYCHO_REG_PCI_ICR_BASE 0x1400u
#define PSYCHO_REG_PCI_ICR_END  0x1600u
#define PSYCHO_REG_OBIO_ICR_BASE 0x1800u
#define PSYCHO_REG_OBIO_ICR_END  0x1900u
#define PSYCHO_REG_PBMA_BASE    0x2000u
#define PSYCHO_REG_PBMA_END     0x20F8u
#define PSYCHO_REG_PBMB_BASE    0x4000u
#define PSYCHO_REG_PBMB_END     0x40F8u

#define PSYCHO_IMR_SLOTS        64u
#define PSYCHO_PCI_IMR_SLOTS    32u
#define PSYCHO_OBIO_IMR_SLOTS   32u

#define PSYCHO_IMR_VALID        (1ULL << 31)
#define PSYCHO_IMR_TID_SHIFT    26u
#define PSYCHO_IMR_TID_MASK     (0x1FULL << PSYCHO_IMR_TID_SHIFT)
#define PSYCHO_ICR_IDLE         0u
#define PSYCHO_ICR_PENDING      3u

/* [PSYCHO] Dual PBM buses per controller (Psycho 0 default apertures) */
#define PSYCHO_PHYS_PBM_BASE    0x1FE00000000ULL
#define PSYCHO_PHYS_PBM_END     0x1FE00FFFFFFULL
#define PSYCHO_PHYS_PCI_CFG     0x1FE01000000ULL
#define PSYCHO_PHYS_PCI_CFG_END 0x1FE01FFFFFFULL
#define PSYCHO_PHYS_PBMA_IO     0x1FE02000000ULL
#define PSYCHO_PHYS_PBMA_IO_END 0x1FE0200FFFFULL
#define PSYCHO_PHYS_PBMB_IO     0x1FE02010000ULL
#define PSYCHO_PHYS_PBMB_IO_END 0x1FE02FFFFFFULL
#define PSYCHO_PHYS_PBMA_MEM    0x1FF00000000ULL
#define PSYCHO_PHYS_PBMA_MEM_END 0x1FF7FFFFFFFULL
#define PSYCHO_PHYS_PBMB_MEM    0x1FF80000000ULL
#define PSYCHO_PHYS_PBMB_MEM_END 0x1FFFFFFFFFFULL

/* PCI Bus numbering convention for Psycho 0 */
#define PSYCHO_BUS_ROOT         0u
#define PSYCHO_BUS_PBMB         1u  /* pci@1f,4000 (33 MHz: EBus2, HME, glm0, glm1, slots) */
#define PSYCHO_BUS_PBMA         2u  /* pci@1f,2000 (66 MHz: expansion slots) */

#define PSYCHO_PCI_MAX_BARS     6u
#define PSYCHO_PCI_MAX_SLOTS    32u

typedef struct {
    t_uint64 vpn;
    t_uint64 pbase;
    uint32   gen;
    uint8    page_shift;
    uint8    valid;
} SPARC_PSYCHO_IOTLB;

typedef struct {
    t_bool   present;
    uint8    mid;
    uint32   ino_base;
    t_uint64 pbm_base;
    t_uint64 cfg_base;
    t_uint64 io_base[2];    /* [0]=PBM A (66MHz), [1]=PBM B (33MHz) */
    t_uint64 mem_base[2];
    t_uint64 ctrl;
    t_uint64 pbma_ctrl;
    t_uint64 pbmb_ctrl;
    t_uint64 iommu_ctrl;
    t_uint64 iommu_tsb;
    uint32   iommu_tlb_gen;
    uint32   iommu_tlb_rr;
    SPARC_PSYCHO_IOTLB iommu_tlb[PSYCHO_IOMMU_TLB_SIZE];
    t_uint64 imr[PSYCHO_IMR_SLOTS];
    uint8    icr[PSYCHO_IMR_SLOTS];
    t_uint64 irq_level_mask;
    t_bool   irq_pending[PSYCHO_IMR_SLOTS];
} SPARC_PSYCHO;

typedef struct {
    t_uint64 bar_mask[PSYCHO_PCI_MAX_BARS]; /* e.g., ~(size - 1) | flags (0 = unused) */
    uint8    cfg[256];
} SPARC_PSYCHO_PCI_FN;

typedef struct {
    SPARC_PSYCHO ctrl[PSYCHO_MAX_CONTROLLERS];
    uint32       num_active;
} SPARC_PSYCHO_BUS;

void sparc_psycho_init(SPARC_PSYCHO_BUS *bus);
void sparc_psycho_reset(SPARC_PSYCHO_BUS *bus);
t_uint64 sparc_psycho_pbm_read(SPARC_PSYCHO *p, uint32 off, uint32 size);
void sparc_psycho_pbm_write(SPARC_PSYCHO *p, uint32 off, uint32 size, t_uint64 val);

/* Interrupt routing & mondo delivery */
uint32 sparc_psycho_route_ino(uint32 pci_bus, uint32 pci_dev, uint32 pin);
void sparc_psycho_set_irq(SPARC_PSYCHO *p, uint32 ino, t_bool level);
t_bool sparc_psycho_has_pending_irq(const SPARC_PSYCHO *p);
t_bool sparc_psycho_deliver_pending(SPARC_PSYCHO *p, SPARC_CPU *cpu);

/* IOMMU VA->PA translation & DMA helpers (atomic SMC invalidation before IRQ) */
t_bool sparc_psycho_iommu_translate(SPARC_PSYCHO *p, t_uint64 dma_addr, t_uint64 *pa_out);
t_bool sparc_psycho_dma_copy_to_guest(SPARC_PSYCHO *p, uint32 dma_addr,
                                      const uint8 *src, uint32 len);
t_bool sparc_psycho_dma_copy_from_guest(SPARC_PSYCHO *p, uint32 dma_addr,
                                        uint8 *dst, uint32 len);

/* Dynamic PCI BAR sizing / relocation helpers (0xFFFFFFFF probe) */
uint32 sparc_psycho_cfg_rd(const uint8 cfg[256], uint32 reg, uint32 size);
void sparc_psycho_cfg_wr_bar(SPARC_PSYCHO_PCI_FN *fn, uint32 reg, uint32 size,
                             uint32 val, t_bool *bar_changed_out);

#endif /* _SPARC_PSYCHO_H_ */
