/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * alpha_isp1020.h - Shared QLogic ISP1020 PCI-to-SCSI Controller Model
 *
 * Used by alcor (KN20AA), miata (Pyxis), and clipper (Tsunami/Typhoon).
 * All controller state is encapsulated in ALPHA_ISP_CTX so Phase 1 SMP/I/O
 * threading can protect each controller instance with a dedicated mutex.
 */

#ifndef ALPHA_ISP1020_H
#define ALPHA_ISP1020_H

#include "alpha_defs.h"

#define ALPHA_ISP_MAX_TARGETS   8u
#define ALPHA_ISP_SRAM_WORDS    65536u
#define ALPHA_ISP_XFER_BUF_SZ   (2u * 1024u * 1024u)

typedef uint32 (*alpha_isp_dma_fn)(const uint8 *iocb, uint8 *buf, uint32 len, t_bool to_host);
typedef void   (*alpha_isp_status_fn)(uint32 handle, uint16 scsi_st, uint16 comp_st, uint16 state, uint32 resid);

typedef struct alpha_isp_ctx ALPHA_ISP_CTX;

typedef struct alpha_isp_ops {
    t_bool (*dma_rd)(uint32 pci_addr, uint8 *buf, uint32 len);
    t_bool (*dma_wr)(uint32 pci_addr, const uint8 *buf, uint32 len);
    void   (*set_pci_irq)(uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);
    /* Optional board hook for non-DKA SCSI targets (e.g. clipper TZ tape / HSZ array).
       Returns TRUE if the target was handled by the board hook. */
    t_bool (*exec_ext_scsi)(const uint8 *iocb, uint32 handle, uint8 tid, uint8 lun,
                            const uint8 *cdb, alpha_isp_dma_fn dma_fn,
                            alpha_isp_status_fn st_fn, uint8 *sense_buf);
} ALPHA_ISP_OPS;

struct alpha_isp_ctx {
    /* Board configuration (set before first use) */
    uint8          *cfg;            /* Pointer to board PCI config space (256 bytes) */
    UNIT           *dka_units;      /* Pointer to board DKA0..DKA7 units array */
    uint32         *dka_blk_sz;     /* Pointer to per-target active sector size (8 entries) */
    uint32          default_irq;    /* Default PCI IRQ bit if cfg[0x3C] is unprogrammed */
    uint32          cd_tid_mask;    /* Bitmask of SCSI targets treated as CD-ROM/DVD */
    const int8     *tid_to_unit;    /* Optional SCSI target -> dka_units[] map (NULL=identity) */
    uint32          num_units;      /* Number of entries in dka_units/dka_blk_sz (0 => 8) */
    const char     *serial_tag;     /* 8-char ASCII serial string for EVPD 0x80/0x83 */
    DEVICE         *debug_dev;      /* Optional SIMH device for sim_debug() */
    uint32          debug_flag;     /* Debug flag bitmask on debug_dev */
    ALPHA_ISP_OPS   ops;

    /* Controller registers & queue state */
    uint16          cfg0;
    uint16          cfg1;
    uint16          icr;
    uint16          isr;
    uint16          sema;
    uint16          hccr;
    uint16          mbox[8];
    uint16          sxp_reg[32];
    uint32          req_addr;
    uint32          rsp_addr;
    uint16          req_len;
    uint16          rsp_len;
    uint16          req_in;
    uint16          req_out;
    uint16          rsp_in;
    uint16          rsp_out;
    uint32          asserted_irq;
    t_bool          fw_loaded;
    uint8           sense[32];
    uint16          risc_ram[ALPHA_ISP_SRAM_WORDS];
};

uint32 alpha_isp_bar0 (const ALPHA_ISP_CTX *ctx);
uint32 alpha_isp_bar1 (const ALPHA_ISP_CTX *ctx);
void   alpha_isp_reset (ALPHA_ISP_CTX *ctx);
void   alpha_isp_eval_irq (ALPHA_ISP_CTX *ctx);
uint16 alpha_isp_reg_rd16 (ALPHA_ISP_CTX *ctx, uint32 off);
void   alpha_isp_reg_wr16 (ALPHA_ISP_CTX *ctx, uint32 off, uint16 val);
uint32 alpha_isp_reg_rd (ALPHA_ISP_CTX *ctx, uint32 off, uint32 lnt);
void   alpha_isp_reg_wr (ALPHA_ISP_CTX *ctx, uint32 off, uint32 val, uint32 lnt);

#endif /* ALPHA_ISP1020_H */
