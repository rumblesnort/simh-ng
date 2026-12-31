/* alpha_sys_defs.h: Alpha 21272 (Tsunami/Typhoon) Clipper system definitions

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TSUNAMI] 21272 Core Logic Chipset Technical Reference Manual (DS-0025A-TE).
   - [CLIPPER] AlphaServer ES40 / DS20 / DP264 System Architecture.
*/

#ifndef ALPHA_SYS_DEFS_H_
#define ALPHA_SYS_DEFS_H_       0

#include "sim_disk.h"

#define ADK_V_GZIP              (DKUF_V_UF + 0)
#define ADK_GZIP                (1u << ADK_V_GZIP)

#define PA_SIZE                 44                      /* 44-bit PA (EV6) */
#define PA_MASK                 0x00000FFFFFFFFFFFULL

/* 21272 Tsunami / Typhoon 44-bit Physical I/O Map ([TSUNAMI] Ch. 2) */

#define TSUNAMI_IO_BASE         0x0000080000000000ULL
#define TSUNAMI_IO_END          0x0000080400000000ULL

#define TSUNAMI_PCI0_MEM_BASE   0x0000080000000000ULL   /* 4GB PCI0 Memory */
#define TSUNAMI_PCI0_MEM_END    0x0000080100000000ULL
#define TSUNAMI_TIG_BASE        0x0000080100000000ULL   /* TIGbus (Flash/IRQ) */
#define TSUNAMI_TIG_END         0x0000080180000000ULL
#define TSUNAMI_PCHIP0_BASE     0x0000080180000000ULL   /* Pchip 0 CSRs */
#define TSUNAMI_PCHIP0_END      0x00000801A0000000ULL
#define TSUNAMI_CCHIP_BASE      0x00000801A0000000ULL   /* Cchip CSRs */
#define TSUNAMI_CCHIP_END       0x00000801B0000000ULL
#define TSUNAMI_DCHIP_BASE      0x00000801B0000000ULL   /* Dchip CSRs */
#define TSUNAMI_DCHIP_END       0x00000801C0000000ULL
#define TSUNAMI_PCI0_IACK_BASE  0x00000801F8000000ULL   /* PCI0 IACK / Special */
#define TSUNAMI_PCI0_IACK_END   0x00000801FC000000ULL
#define TSUNAMI_PCI0_IO_BASE    0x00000801FC000000ULL   /* 32MB PCI0 I/O */
#define TSUNAMI_PCI0_IO_END     0x00000801FE000000ULL
#define TSUNAMI_PCI0_CFG_BASE   0x00000801FE000000ULL   /* 16MB PCI0 Config */
#define TSUNAMI_PCI0_CFG_END    0x00000801FF000000ULL
#define TSUNAMI_PCI1_MEM_BASE   0x0000080200000000ULL   /* 4GB PCI1 Memory */
#define TSUNAMI_PCI1_MEM_END    0x0000080300000000ULL
#define TSUNAMI_PCHIP1_BASE     0x0000080380000000ULL   /* Pchip 1 CSRs */
#define TSUNAMI_PCHIP1_END      0x00000803A0000000ULL
#define TSUNAMI_PCI1_IACK_BASE  0x00000803F8000000ULL   /* PCI1 IACK / Special */
#define TSUNAMI_PCI1_IACK_END   0x00000803FC000000ULL
#define TSUNAMI_PCI1_IO_BASE    0x00000803FC000000ULL   /* 32MB PCI1 I/O */
#define TSUNAMI_PCI1_IO_END     0x00000803FE000000ULL
#define TSUNAMI_PCI1_CFG_BASE   0x00000803FE000000ULL   /* 16MB PCI1 Config */
#define TSUNAMI_PCI1_CFG_END    0x00000803FF000000ULL
#define ROMBASE                 0x0000080100000000ULL   /* Flash ROM / TIGbus base */
#define ROMSIZE                 0x0000000004000000ULL
#define ALPHA_ROM_MAGIC0        0xEA030001u
#define ALPHA_ROM_MAGIC1        0x15FCFFFEu
#define ALPHA_ROM_HDR_MIN       0x20u
#define ALPHA_ROM_HDR_MAX       0x200u
void pal_srom_init (t_uint64 entry, t_uint64 memsize);

/* Shared peripheral platform hooks */

t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len);
t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len);
extern t_uint64 pyxis_int_mask;
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit);
uint32 clipper_pci_route_drir (uint32 bus, uint32 slot, uint32 pin);
uint32 clipper_pci_cfg_probe (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt);
void pyxis_set_irq (uint32 irq, t_bool active);
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);

/* Optional Symbios 53C875 PCI UltraSCSI HBA (clipper_sym.c, disabled by default) */
t_bool sym_is_enabled (void);
void   sym_get_slot (uint32 *bus_out, uint32 *dev_out);
uint32 sym_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
void   sym_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
uint32 sym_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void   sym_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
uint32 sym_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
void   sym_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
t_stat alpha_disk_read_bytes (UNIT *uptr, t_offset byte_off, uint8 *buf, uint32 len, uint32 *bytes_read);
t_stat alpha_disk_write_bytes (UNIT *uptr, t_offset byte_off, const uint8 *buf, uint32 len, uint32 *bytes_written);
t_stat alpha_disk_attach (UNIT *uptr, CONST char *cptr, uint32 sector_size);
t_stat alpha_disk_detach (UNIT *uptr);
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
t_offset alpha_disk_size (UNIT *uptr);
void alpha_disk_flush (UNIT *uptr);
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi);
t_bool alpha_vga_enabled (void);
void isa_set_irq_ext (uint32 irq, t_bool active);
void ev6_set_irq_pin (uint32 pin, t_bool active);

#endif
