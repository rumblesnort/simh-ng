/* alpha_sys_defs.h: Alpha 21171/21172 (CIA) Alcor system definitions

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [CIA] DECchip 21171/21172 Core Logic Technical Reference Manual.
   - [ALCOR] AlphaStation 500/600 (KN20AA) System Architecture.
*/

#ifndef ALPHA_SYS_DEFS_H_
#define ALPHA_SYS_DEFS_H_       0

#include "sim_disk.h"

#define ADK_V_GZIP              (DKUF_V_UF + 0)
#define ADK_GZIP                (1u << ADK_V_GZIP)

#define PA_SIZE                 40                      /* 40-bit PA (EV5) */
#define PA_MASK                 0x000000FFFFFFFFFFULL

/* 21171/21172 CIA 40-bit Physical I/O Map */

#define CIA_BASE                0x0000008000000000ULL
#define CIA_END                 0x0000008C00000000ULL

#define CIA_SPARSE_MEM_BASE     0x0000008000000000ULL   /* Sparse PCI Mem Reg 1/2/3 [CIA] */
#define CIA_SPARSE_MEM_END      0x0000008580000000ULL
#define CIA_SPARSE_IO_BASE      0x0000008580000000ULL   /* 2GB Sparse PCI I/O */
#define CIA_SPARSE_IO_END       0x0000008600000000ULL
#define CIA_DENSE_MEM_BASE      0x0000008600000000ULL   /* 4GB Dense PCI Mem */
#define CIA_DENSE_MEM_END       0x0000008700000000ULL
#define CIA_CFG_BASE            0x0000008700000000ULL   /* Sparse PCI Config */
#define CIA_CFG_END             0x0000008720000000ULL
#define CIA_IACK_BASE           0x0000008720000000ULL   /* PCI IACK / Special */
#define CIA_IACK_END            0x0000008740000000ULL
#define CIA_CSR_BASE            0x0000008740000000ULL   /* CIA Main CSRs */
#define CIA_CSR_END             0x0000008760000000ULL
#define CIA_WIN_BASE            0x0000008760000000ULL   /* CIA Addr Trans/Win */
#define CIA_WIN_END             0x0000008780000000ULL
#define ALCOR_GRU_BASE          0x0000008780000000ULL   /* Alcor GRU Interrupts */
#define ALCOR_GRU_END           0x0000008780010000ULL
#define CIA_BWX_MEM_BASE        0x0000008800000000ULL   /* 4GB EV56 BWX PCI Mem [CIA] */
#define CIA_BWX_MEM_END         0x0000008900000000ULL
#define CIA_BWX_IO_BASE         0x0000008900000000ULL   /* 4GB EV56 BWX PCI I/O [CIA] */
#define CIA_BWX_IO_END          0x0000008A00000000ULL
#define CIA_BWX_CFG0_BASE       0x0000008A00000000ULL   /* 4GB EV56 BWX PCI Cfg0 [CIA] */
#define CIA_BWX_CFG0_END        0x0000008B00000000ULL
#define CIA_BWX_CFG1_BASE       0x0000008B00000000ULL   /* 4GB EV56 BWX PCI Cfg1 [CIA] */
#define CIA_BWX_CFG1_END        0x0000008C00000000ULL

#define ROMBASE                 0x000000FFF0000000ULL   /* Flash ROM base */
#define ROMSIZE                 0x0000000000200000ULL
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
void pyxis_set_irq (uint32 irq, t_bool active);
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);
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

#endif
