/* alpha_sys_defs.h: DEC 3000 (KN15AA, EV4 + TURBOchannel) system definitions

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [KN15AA] DEC 3000 Model 500/500S/400/400S Technical Summary.
   - [TC]     TURBOchannel Hardware Specification.
*/

#ifndef ALPHA_SYS_DEFS_H_
#define ALPHA_SYS_DEFS_H_       0

#include "sim_disk.h"

#define ADK_V_GZIP              (DKUF_V_UF + 0)
#define ADK_GZIP                (1u << ADK_V_GZIP)

#define PA_SIZE                 40                      /* 40-bit PA */
#define PA_MASK                 0x000000FFFFFFFFFFULL

/* KN15AA TURBOchannel 34-bit Physical Space */
#define TC_SLOT0_SPARSE         0x0000000110000000ULL
#define TC_SLOT1_SPARSE         0x0000000130000000ULL
#define TC_SLOT2_SPARSE         0x0000000150000000ULL
#define TC_SLOT3_SPARSE         0x0000000170000000ULL
#define TC_SLOT4_SPARSE         0x0000000190000000ULL
#define TC_SLOT5_SPARSE         0x00000001B0000000ULL
#define TC_SLOT6_SPARSE         0x00000001D0000000ULL   /* TCDS Dual NCR53C94 */
#define TC_SLOT7_SPARSE         0x00000001F0000000ULL   /* Core IOASIC */
#define TC_DENSE_OFFSET         0x0000000010000000ULL

/* KN15AA System Control Registers (Dense) */
#define KN15AA_IOSLOT           0x00000001C2000000ULL
#define KN15AA_IOSLOT_MASK      0x00000001C2000020ULL
#define KN15AA_IMR_RD           0x00000001C2400000ULL
#define KN15AA_SGMAP_BASE       0x00000001C2800000ULL
#define KN15AA_IMR_WR           0x00000001C281FFFCULL
#define KN15AA_IR               0x00000001D4800000ULL
#define KN15AA_ERR              0x00000001D4C00000ULL   /* KN15AA TC/DMA error status (0 = no errors) */
#define KN15AA_SGMAP2_BASE      0x00000001D5000000ULL   /* KN15AA TC S/G map (stride 8, PFN=bits<22:4>, V=bit<23>) */
#define KN15AA_SGMAP2_END       0x00000001D5040000ULL

/* Slot 0: PMAG-BA (CX) 1024x864x8 Color Frame Buffer */
#define CFB_SPARSE_BASE         0x0000000110000000ULL
#define CFB_SPARSE_END          0x0000000110800000ULL
#define CFB_DENSE_BASE          0x0000000100000000ULL
#define CFB_DENSE_END           0x0000000100400000ULL

/* Slot 6: TCDS Dual NCR 53C94 */
#define TCDS_SPARSE_BASE        0x00000001D0000000ULL
#define TCDS_SPARSE_END         0x00000001D0800000ULL
#define TCDS_DENSE_BASE         0x00000001C0000000ULL
#define TCDS_DENSE_END          0x00000001C0800000ULL

/* Slot 7: Core IOASIC */
#define IOASIC_SPARSE_BASE      0x00000001F0000000ULL
#define IOASIC_SPARSE_END       0x00000001F0800000ULL
#define IOASIC_DENSE_BASE       0x00000001E0000000ULL
#define IOASIC_DENSE_END        0x00000001E0800000ULL

#define ROMBASE                 0x000000FFF0000000ULL
#define ROMSIZE                 0x0000000000200000ULL
#define ALPHA_ROM_MAGIC0        0xEA030001u
#define ALPHA_ROM_MAGIC1        0x15FCFFFEu
#define ALPHA_ROM_HDR_MIN       0x20u
#define ALPHA_ROM_HDR_MAX       0x200u

void pal_srom_init (t_uint64 entry, t_uint64 memsize);
t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt);

/* Shared storage helpers (alpha_storage.c) */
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

/* PCI/ISA stubs for shared alpha_periph.c */
extern t_uint64 pyxis_int_mask;
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len);
t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len);
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit);
void pyxis_set_irq (uint32 irq, t_bool active);
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi);
t_bool alpha_vga_enabled (void);
void isa_set_irq_ext (uint32 irq, t_bool active);

#endif
