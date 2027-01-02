/* alpha_sys_defs.h: DEC AlphaServer 8200 / 8400 (TurboLaser) system definitions

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TL-TM]    AlphaServer 8200/8400 System Technical Manual (EK-T8030-TM)
   - [KN8AE-TM] KN8AE CPU Module Technical Reference (EK-KN8AE-TM)
   - [DWLPB-TM] DWLPA / DWLPB PCI Bus Adapter Technical Manual (EK-DWLPB-TM)
   - [NETBSD-ALPHA] NetBSD/alpha TLSB/GBUS/DWLPX register cross-reference
*/

#ifndef ALPHA_SYS_DEFS_H_
#define ALPHA_SYS_DEFS_H_       0

#include "sim_disk.h"

#define ADK_V_GZIP              (DKUF_V_UF + 0)
#define ADK_GZIP                (1u << ADK_V_GZIP)

#define PA_SIZE                 40                      /* 40-bit PA (EV5/EV56) [TL-TM] */
#define PA_MASK                 0x000000FFFFFFFFFFULL

/* ======================================================================
   TurboLaser 40-Bit Physical Address Map [TL-TM] [KN8AE-TM] [DWLPB-TM]
   ====================================================================== */

/* KFTIA / DWLPB PCI Hoses 0..3 (32 MB compact aperture per hose) */
#define DWLPB_BASE              0x000000FF80000000ULL
#define DWLPB_HOSE_STRIDE       0x0000000002000000ULL   /* 32 MB per hose */
#define DWLPB_MAX_HOSES         4u
#define DWLPB_END               0x000000FF88000000ULL

/* TLSB 9-Slot System Bus Node CSR Space (4 MB per node, nodes 0..8) [TL-TM] */
#define TLSB_NODE_BASE          0x000000FF88000000ULL
#define TLSB_NODE_STRIDE        0x0000000000400000ULL   /* 1 << 22 (4 MB) */
#define TLSB_NUM_NODES          9u
#define TLSB_NODE_END           0x000000FF90000000ULL

/* Primary KN8AE GBUS Space (Console UARTs, MC146818 RTC, WHAMI, Flash, SCM/OCP) [KN8AE-TM] */
#define TLSB_GBUS_BASE          0x000000FF90000000ULL
#define TLSB_GBUS_END           0x000000FFD0000000ULL

/* Flash ROM window (clean-room PALcode / SRM image) */
#define ROMBASE                 0x000000FFF0000000ULL
#define ROMSIZE                 0x0000000000200000ULL
#define ALPHA_ROM_MAGIC0        0xEA030001u
#define ALPHA_ROM_MAGIC1        0x15FCFFFEu
#define ALPHA_ROM_HDR_MIN       0x20u
#define ALPHA_ROM_HDR_MAX       0x200u

void pal_srom_init (t_uint64 entry, t_uint64 memsize);

/* ======================================================================
   Shared Alpha Peripheral Platform Hooks (100% Reuse of alpha_*.c)
   ====================================================================== */

t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len);
t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len);
extern t_uint64 pyxis_int_mask;
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit);
void   pyxis_set_irq (uint32 irq, t_bool active);
void   pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);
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
void   alpha_disk_flush (UNIT *uptr);
void   alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi);
t_bool alpha_vga_enabled (void);
void   isa_set_irq_ext (uint32 irq, t_bool active);

/* TurboLaser live bus-probing helpers (used by alpha_banner.c) */
uint32 turbolaser_tlsb_read_tldev (uint32 node);
t_uint64 turbolaser_tlsb_node_mem_bytes (uint32 node);
uint32 turbolaser_pci_cfg_probe (uint32 hose, uint32 slot, uint32 func, uint32 reg, uint32 lnt);
void   sym_get_slot (uint32 *bus_out, uint32 *dev_out);

#endif /* ALPHA_SYS_DEFS_H_ */
