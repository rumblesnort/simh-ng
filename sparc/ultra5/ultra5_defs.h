/* ultra5_defs.h: Sun Ultra 5 (sun4u / Sabre + Simba + EBus2) board definitions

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
     [US2I]   UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
     [SIMBA]  SME2411BGA-66 Advanced PCI Bridge (APB) User's Manual (Part No. 805-1251-01)
     [PCIO]   STP2003QFP PCI Input Output Controller (PCIO) User's Manual (Part No. 802-7837-01)
     [CMD646] CMD Technology PCI0646 Dual Channel PCI IDE Data Sheet
     Factual address/INO cross-reference: NetBSD sparc64 & QEMU sun4u (no code copied).
*/

#ifndef _ULTRA5_DEFS_H_
#define _ULTRA5_DEFS_H_ 0

#include "sparc_defs.h"

/* Ultra 5 Physical Address Map (41-bit UPA) */
#define U5_PHYS_RAM_BASE    0x00000000000ULL
#define U5_PHYS_SABRE_PBM   0x1FE00000000ULL
#define U5_PHYS_SABRE_END   0x1FE00FFFFFFULL
#define U5_PHYS_PCI_CFG     0x1FE01000000ULL
#define U5_PHYS_PCI_CFG_END 0x1FE01FFFFFFULL
#define U5_PHYS_PCI_IO      0x1FE02000000ULL
#define U5_PHYS_PCI_IO_END  0x1FE02FFFFFFULL
#define U5_PHYS_PCI_MEM     0x1FF00000000ULL
#define U5_PHYS_PCI_MEM_END 0x1FFFFFFFFFFULL
#define U5_PHYS_PROM        0x1FFF0000000ULL
#define U5_PROM_SIZE        (512u * 1024u)
#define U5_PROM_TREE_OFF    0x50000u  /* 128 KB: runtime-serialized board OFW device tree (RO to guest) */
#define U5_PROM_TREE_SIZE   0x20000u
#define U5_PROM_SCRATCH_OFF 0x70000u  /* Top 64 KB: writable OBP runtime scratch SRAM */
#define U5_PHYS_PROM_END    (U5_PHYS_PROM + U5_PROM_SIZE - 1ULL)

/* PCI Topology */
#define U5_PCI_VID_SUN      0x108E
#define U5_PCI_DID_SABRE    0xA000
#define U5_PCI_DID_SIMBA    0x5000
#define U5_PCI_DID_EBUS2    0x1000
#define U5_PCI_DID_HME      0x1001
#define U5_PCI_VID_CMD      0x1095
#define U5_PCI_DID_CMD646   0x0646
#define U5_PCI_VID_ATI      0x1002
#define U5_PCI_DID_M64      0x4754

/* EBus2 BAR0/BAR1 default PCI Mem bases */
#define U5_EBUS_BAR0_BASE   0xF0000000u
#define U5_EBUS_BAR1_BASE   0xF1000000u
#define U5_HME_BAR0_BASE    0xF2000000u
#define U5_M64_BAR0_BASE    0xE0000000u
#define U5_M64_BAR0_SIZE    0x01000000u
#define U5_MSER_BAR0_BASE   0xC400u
#define U5_MSER_BAR1_BASE   0xC420u
#define U5_MSER_A_BAR0_BASE 0x200000u
#define U5_MSER_A_BAR1_BASE 0x200020u
#define U5_SIMBA_A_IO_BASE  0x200000u
#define U5_SIMBA_A_IO_SIZE  0x200000u
#define U5_SIMBA_A_MEM_BASE 0xA0000000u
#define U5_SIMBA_A_MEM_SIZE 0x20000000u
#define U5_MSER_CFG_SLOT    (32u + 4u)
#define U5_PCI_VID_OXFORD   0x1415u
#define U5_PCI_DID_OX954    0x9501u
#define U5_PCI_VID_SYMBIOS  0x1000u
#define U5_PCI_DID_53C875   0x000Fu
#define U5_GLM_A_IO_BASE    0x201000u
#define U5_GLM_A_MEM_BASE   0xA0000000u
#define U5_GLM_B_IO_BASE    0xC800u
#define U5_GLM_B_MEM_BASE   0xF3000000u

/* Sabre INO Interrupt Numbers */
#define U5_INO_IDE          0x1C
#define U5_INO_MSER         0x1D
#define U5_INO_HME          0x21
#define U5_INO_M64          0x22
/* [PCIO] Sun Ultra 5 SUNW,CS4231 interrupt #0 (0x23) is record DMA; #1 (0x24) is play DMA. */
#define U5_INO_CS4231_REC   0x23
#define U5_INO_CS4231_PLAY  0x24
#define U5_INO_POWER        0x25
#define U5_INO_SU_KBD       0x29
#define U5_INO_SU_MSE       0x2A
#define U5_INO_SE           0x2B

extern DEVICE rom_dev;
extern DEVICE sabre_dev;
extern DEVICE ebus_dev;
extern DEVICE rtc_dev;
extern DEVICE se_dev;
extern DEVICE ide_dev;
extern DEVICE hme_dev;
extern DEVICE hme1_dev;
extern DEVICE m64_dev;
extern DEVICE mser_dev;
extern DEVICE glm_dev;
extern DEVICE glmb_dev;
extern DEVICE st_dev;

/* Board helpers */
void ultra5_set_irq(uint32 ino, t_bool level);
uint32 ultra5_pci_route_ino(uint32 bus, uint32 dev, uint32 pin);
void ultra5_pci_reinit_cfg(void);
void ultra5_mser_set_bars(uint32 bar0, uint32 bar1);
void ultra5_mser_get_bars(uint32 *bar0_out, uint32 *bar1_out);
void ultra5_mser_get_slot(uint32 *bus_out, uint32 *dev_out);
uint32 ultra5_mser_get_ino(void);
t_bool ultra5_mser_is_enabled(void);
t_bool ultra5_mser_io_read(uint32 port, uint32 size, t_uint64 *val);
t_bool ultra5_mser_io_write(uint32 port, uint32 size, t_uint64 val);
t_bool ultra5_glm_is_enabled(void);
void ultra5_glm_get_slot(uint32 *bus_out, uint32 *dev_out);
void ultra5_glm_set_bars(uint32 fn, uint32 bar0, uint32 bar1, uint32 bar2, uint8 cmd);
void ultra5_glm_get_bars(uint32 fn, uint32 *bar0_out, uint32 *bar1_out, uint32 *bar2_out);
uint32 ultra5_glm_get_ino(uint32 fn);
void ultra5_glm_quiesce(void);
t_bool ultra5_glm_io_read(uint32 port, uint32 size, t_uint64 *val);
t_bool ultra5_glm_io_write(uint32 port, uint32 size, t_uint64 val);
t_bool ultra5_glm_mem_read(uint32 addr, uint32 size, t_uint64 *val);
t_bool ultra5_glm_mem_write(uint32 addr, uint32 size, t_uint64 val);
void ultra5_glm_get_inquiry(uint32 fn, uint32 tid, t_bool *present_out,
                            uint8 *dev_type_out, t_uint64 *blocks_out,
                            uint32 *blk_sz_out, char *vendor_out,
                            char *product_out, char *rev_out);
t_bool ultra5_iommu_translate(t_uint64 dma_addr, t_uint64 *pa);
t_bool ultra5_dma_copy_to_guest(uint32 dma_addr, const uint8 *src, uint32 len);
t_bool ultra5_dma_copy_from_guest(uint32 dma_addr, uint8 *dst, uint32 len);
t_uint64 ultra5_hme_read(uint32 off, uint32 size);
void ultra5_hme_write(uint32 off, uint32 size, t_uint64 val);
t_uint64 ultra5_hme_read_inst(uint32 idx, uint32 off, uint32 size);
void ultra5_hme_write_inst(uint32 idx, uint32 off, uint32 size, t_uint64 val);
void ultra5_hme_set_ino(uint32 idx, uint32 ino);
void ultra5_hme_get_mac(uint32 idx, uint8 mac_out[6]);
#if SPARC_MACH_BUS == SPARC_BUS_SBUS && !SPARC_MACH_HAS_HME
void ultra5_net_tx_frame(const uint8 *pkt, uint32 len);
void ultra5_net_set_filter(const uint8 mac[6], t_bool promisc, t_bool all_multi);
void ultra5_net_rx_kick(void);
void sbus_le_reset(void);
t_bool sbus_le_rx_active(void);
void sbus_le_deliver_rx(const uint8 *data, uint32 len);
#endif
t_uint64 ultra5_m64_read(uint32 off, uint32 size);
void ultra5_m64_write(uint32 off, uint32 size, t_uint64 val);
t_bool ultra5_m64_screen_console(void);
t_bool ultra5_m64_window_open(void);
void ultra5_m64_handle_close(void);
void ultra5_m64_get_res(uint32 *w_out, uint32 *h_out);
void ultra5_m64_refresh_splash(void);
void ultra5_get_nvram_mac(uint8 mac_out[6]);
uint32 ultra5_get_hostid(void);
t_bool ultra5_periph_sleep_enabled(void);
t_bool ultra5_sleep_trace_enabled(void);
t_bool ultra5_cs4231_is_active(void);
void ultra5_cs4231_tick(void);
void ultra5_m64_wake(void);
void ultra5_se_inject_rx(uint8 c);
void ultra5_kbd_event(uint8 sun_code, t_bool down);
void ultra5_mse_event(int32 dx, int32 dy, uint8 buttons);
t_bool ultra5_ide_read_sectors(int unit, t_uint64 lba, uint32 count, uint8 *buf);
t_bool ultra5_ide_write_sectors(int unit, t_uint64 lba, uint32 count, const uint8 *buf);
t_bool ultra5_ide_is_attached(int unit);
t_bool ultra5_ide_is_cdrom(int unit);
uint32 ultra5_ide_sector_count(int unit);
void ultra5_prom_init_tree(void);
void ultra5_prom_refresh_sram(void);
void ultra5_prom_get_ide_info(int unit, t_bool *present_out, t_bool *atapi_out,
                              uint32 *sectors_out, char *model_out, uint32 model_sz);
void ultra5_prom_patch_u32(uint32 off, uint32 val);
void ultra5_prom_patch_u64(uint32 off, t_uint64 val);
uint32 ultra5_prom_read_u32(uint32 off);
void ultra5_prom_write_bytes(uint32 off, const void *src, uint32 len);
void ultra5_prom_zero_scratch(void);
t_stat ultra5_prom_boot_device(int ide_unit);
t_stat ultra5_prom_boot_scsi(uint32 ch, uint32 tid, t_bool is_cdrom);

#endif /* _ULTRA5_DEFS_H_ */
