/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * alpha_cia.h - Shared DEC CIA/Pyxis PCI Config & Page-Chunked DMA Helpers
 *
 * Used by alcor (KN20AA CIA), miata (Pyxis), and clipper (Tsunami/Pchip0).
 * Keeps DMA translation and 8 KB page-chunked memcpy/invalidation in one
 * place so Phase 1 SMP/I/O threading protects DMA coherency consistently.
 */

#ifndef ALPHA_CIA_H
#define ALPHA_CIA_H

#include "alpha_defs.h"

typedef t_bool (*alpha_dma_trans_fn)(uint32 pci_addr, t_uint64 *phys_addr);

/* PCI configuration space byte-granular write helper respecting RO range */
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt,
                             uint32 ro_lo, uint32 ro_hi);

/* DEC 21171 CIA / 21174 Pyxis 4-window direct & scatter-gather DMA translation */
t_bool alpha_cia_dma_trans (const uint32 *w_base, const uint32 *w_mask,
                            const uint32 *t_base, uint32 pci_addr,
                            t_uint64 *phys_addr);

/* Page-chunked 8 KB PCI DMA read/write using a board-supplied translator */
t_bool alpha_dma_rd_pages (alpha_dma_trans_fn trans_fn, uint32 pci_addr,
                           uint8 *buf, uint32 len, DEVICE *dbg_dev,
                           uint32 dbg_flag);
t_bool alpha_dma_wr_pages (alpha_dma_trans_fn trans_fn, uint32 pci_addr,
                           const uint8 *buf, uint32 len, DEVICE *dbg_dev,
                           uint32 dbg_flag);

#endif /* ALPHA_CIA_H */
