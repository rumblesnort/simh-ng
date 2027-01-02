/* ip27_defs.h: SGI Origin 200 (IP27 / Speedo) definitions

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
     [R10KUM]      MIPS R10000 Microprocessor User's Manual v2.0
     [ORIGIN200]   SGI Origin 200 Server Owner's Guide & Technical Report
     [SGI-SN0]     SGI Origin 2000/SN0 Hub & Bridge ASIC Programmer's Guides
     [ISP1040]     QLogic ISP1040B PCI-to-UltraSCSI Controller Technical Manual
     [IOC3]        SGI IOC3 PCI SuperIO Technical Reference (NS16550A/M48T35)
     [ARCS64]      SGI ARCS / 64-Bit Firmware Specification (SPB/KLCONFIG/GDA)
     [OPENBSD-SGI] OpenBSD arch/sgi (factual register offsets only; zero code copied)
*/

#ifndef _IP27_DEFS_H_
#define _IP27_DEFS_H_ 0

#include "mips_defs.h"

/* SN0 XKPHYS sub-region markers preserved in mips_vtop() for is_r10k ([SGI-SN0]) */
#define IP27_PA_SUBREG_MASK     0x0600000000000000ULL
#define IP27_PA_IO_BIT          0x0200000000000000ULL  /* 0x9200... */
#define IP27_PA_MSPEC_BIT       0x0400000000000000ULL  /* 0x9400... */
#define IP27_PA_HSPEC_BIT       0x0600000000000000ULL  /* 0x9600... */
#define IP27_PA_ADDR_MASK       0x00000FFFFFFFFFFFULL

/* PROM & HSPEC sizes */
#define IP27_PROM_BASE          0x1FC00000ULL
#define IP27_PROM_SIZE          (1024u * 1024u)
#define IP27_HSPEC_SIZE         (1024u * 1024u)

/* Hub Local Register Space (inside IP27_PA_IO_BIT):
   Direct window:     0x00000000..0x007FFFFF
   LOCAL_HUB alias:   0x01000000..0x017FFFFF ([SGI-SN0]) */
#define IP27_HUB_BASE           0x00000000ULL
#define IP27_HUB_END            0x00800000ULL
#define IP27_HUB_ALIAS_BASE     0x01000000ULL
#define IP27_HUB_ALIAS_END      0x01800000ULL

/* Hub PI registers ([SGI-SN0]) */
#define HUB_PI_CPU_NUM          0x000020u
#define HUB_PI_CALIAS_SIZE      0x000038u
#define HUB_PI_RT_COUNT         0x030000u
#define HUB_PI_RT_COMPARE_A     0x030008u
#define HUB_PI_RT_COMPARE_B     0x030010u
#define HUB_PI_INT_PEND0        0x040000u
#define HUB_PI_INT_PEND1        0x040008u
#define HUB_PI_INT_PEND_MOD     0x040010u
#define HUB_PI_INT_MASK0_A      0x040020u
#define HUB_PI_INT_MASK1_A      0x040028u
#define HUB_PI_INT_MASK0_B      0x040030u
#define HUB_PI_INT_MASK1_B      0x040038u
#define HUB_PI_CC_PEND_SET_A    0x040050u
#define HUB_PI_CC_PEND_SET_B    0x040058u
#define HUB_PI_CC_PEND_CLR_A    0x040060u
#define HUB_PI_CC_PEND_CLR_B    0x040068u

/* Hub MD registers ([SGI-SN0]) */
#define HUB_MD_MEMORY_CONFIG    0x200000u

/* Hub II registers ([SGI-SN0]) */
#define HUB_II_WID_ID           0x400000u
#define HUB_II_WSTAT            0x400008u
#define HUB_II_WCR              0x400020u
#define HUB_II_IBLS0            0x410000u
#define HUB_II_WID_ID_VAL       0xC1020013u  /* Hub XIO Widget ID */

/* Hub NI registers ([SGI-SN0]) */
#define HUB_NI_STATUS_REV_ID    0x600000u
/* IP27 SN0 Hub rev 2.3 (bits [11:8]=3 rev, bits [15:12]=0 chipid=Hub) */
#define HUB_NI_STATUS_REV_VAL   0x0000000000000300ULL

/* Bridge XIO-to-PCI ASIC (Widget 0xF, [SGI-SN0]) */
#define IP27_BRIDGE_BASE        0x0F000000ULL
#define IP27_BRIDGE_END         0x0FFFFFFFULL
#define IP27_BRIDGE_ALIAS_BASE  0x1F000000ULL
#define IP27_BRIDGE_ALIAS_END   0x1FFFFFFFULL
#define BRIDGE_WID_ID_VAL       0xC0020013u  /* Bridge XIO Widget ID */

/* Bridge register offsets (big-endian 32-bit registers at +4 or +0) */
#define BRIDGE_WID_ID           0x000004u
#define BRIDGE_WID_STAT         0x00000Cu
#define BRIDGE_WID_CONTROL      0x000024u
#define BRIDGE_WID_INT_UPPER    0x000074u
#define BRIDGE_WID_INT_LOWER    0x00007Cu
#define BRIDGE_INT_STATUS       0x000104u
#define BRIDGE_INT_ENABLE       0x00010Cu
#define BRIDGE_INT_RST_STAT     0x000114u
#define BRIDGE_INT_MODE         0x00011Cu
#define BRIDGE_INT_DEVICE       0x000124u
#define BRIDGE_INT_HOST_BASE    0x000134u
#define BRIDGE_DEVICE_BASE      0x000204u
#define BRIDGE_ATE_RAM_BASE     0x010000u
#define BRIDGE_ATE_RAM_COUNT    512u
#define BRIDGE_PCI_CFG_BASE     0x020000u
#define BRIDGE_PCI_CFG_END      0x028000u
#define BRIDGE_DEVIO_BASE       0x200000u
#define BRIDGE_DEVIO_END        0xFFFFFFu

/* Bridge PCI slot assignments (Origin 200 Speedo) */
#define IP27_PCI_DEV_ISP0       0u
#define IP27_PCI_DEV_ISP1       1u
#define IP27_PCI_DEV_IOC3       2u
#define IP27_PCI_MAX_DEVS       8u

/* Bridge PCI Mem / DevIO sub-windows (relative to IP27_BRIDGE_BASE) */
#define IP27_ISP0_MMIO_OFF      0x200000u
#define IP27_ISP0_MMIO_SIZE     0x010000u
#define IP27_ISP1_MMIO_OFF      0x210000u
#define IP27_ISP1_MMIO_SIZE     0x010000u
#define IP27_IOC3_MMIO_OFF      0x220000u
#define IP27_IOC3_MMIO_SIZE     0x0E0000u

/* Bridge Direct-Mapped DMA window ([SGI-SN0]) */
#define BRIDGE_DIRECT_DMA_BASE  0x80000000u

/* IOC3 internal offsets (relative to IP27_IOC3_MMIO_OFF, [IOC3]) */
#define IOC3_PCI_ID             0x00000u
#define IOC3_PCI_SCR            0x00004u
#define IOC3_PCI_LAT            0x0000Cu
#define IOC3_SIO_IR             0x0001Cu
#define IOC3_SIO_IES            0x00020u
#define IOC3_SIO_IEC            0x00024u
#define IOC3_SIO_CR             0x00028u
#define IOC3_GPCR_S             0x00030u
#define IOC3_GPCR_C             0x00034u
#define IOC3_EMCR               0x00040u
#define IOC3_EISR               0x00044u
#define IOC3_EIER               0x00048u
#define IOC3_UART_B_OFF         0x20170u
#define IOC3_UART_A_OFF         0x20178u
#define IOC3_NVRAM_OFF          0x30000u
#define IOC3_NVRAM_SIZE         0x01000u

/* Debug flags */
#define IP27_DBG_HUB            0x0001u
#define IP27_DBG_BRIDGE         0x0002u
#define IP27_DBG_IOC3           0x0004u
#define IP27_DBG_ISP            0x0008u

/* Devices */
extern DEVICE ip27_dev;
extern DEVICE rom_dev;
extern DEVICE ioc3_dev;
extern DEVICE ttya_dev;
extern DEVICE ef_dev;
extern DEVICE isp0_dev;
extern DEVICE isp1_dev;

/* Hub interface */
void    ip27_cpu_config_init(MIPS_CPU *c);
uint8  *ip27_dma_ram_ptr(t_uint64 pa, uint32 len);
void    ip27_hub_irq_set(uint32 bit);
void    ip27_hub_irq_clr(uint32 bit);
void    ip27_hub_reset(void);
uint64_t ip27_hub_read(uint32 off, uint32 width);
void    ip27_hub_write(uint32 off, uint32 width, uint64_t val);

/* Bridge interface */
void    ip27_bridge_reset(void);
uint32  ip27_bridge_read(uint32 off, uint32 width);
void    ip27_bridge_write(uint32 off, uint32 width, uint32 val);
void    ip27_bridge_pci_irq(uint32 pci_dev, t_bool assert);
t_bool  ip27_bridge_dma_rd(uint32 pci_addr, uint8 *buf, uint32 len);
t_bool  ip27_bridge_dma_wr(uint32 pci_addr, const uint8 *buf, uint32 len);

/* IOC3 interface */
void    ip27_ioc3_reset(void);
uint32  ip27_ioc3_mmio_base(void);
uint32  ip27_ioc3_read(uint32 off, uint32 width);
void    ip27_ioc3_write(uint32 off, uint32 width, uint32 val);
uint32  ip27_ioc3_pci_cfg_read(uint32 reg);
void    ip27_ioc3_pci_cfg_write(uint32 reg, uint32 val);

/* ISP1040B interface (ctrl = 0 or 1) */
void    ip27_isp_reset(uint32 ctrl);
void    ip27_isp_reset_chip(uint32 ctrl);
uint32  ip27_isp_mmio_base(uint32 ctrl);
uint32  ip27_isp_read(uint32 ctrl, uint32 off, uint32 width);
void    ip27_isp_write(uint32 ctrl, uint32 off, uint32 width, uint32 val);
uint32  ip27_isp_pci_cfg_read(uint32 ctrl, uint32 reg);
void    ip27_isp_pci_cfg_write(uint32 ctrl, uint32 reg, uint32 val);

/* PROM interface */
t_bool  ip27_prom_read(uint32 off, uint32 width, t_uint64 *val);

#endif /* _IP27_DEFS_H_ */
