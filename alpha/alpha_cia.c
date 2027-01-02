/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * alpha_cia.c - Shared DEC CIA/Pyxis PCI Config & Page-Chunked DMA Helpers
 */

#include "alpha_cia.h"
#include "alpha_sys_defs.h"
#include <string.h>

extern void alpha_ifetch_invalidate_phys (t_uint64 pa, t_uint64 len);

/*
 * OS QUIRK (Linux alpha PCI bus walk): preserves Rev/ProgIF/Class (0x08-0x0B)
 * and Header Type (0x0E) as read-only; 32-bit writes to 0x0C previously
 * clobbered p2p_cfg[0x0E], causing Linux to ignore PCI bus 1 (tlp0 + isp0).
 */
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt,
                             uint32 ro_lo, uint32 ro_hi)
{
uint32 nbytes = (lnt >= L_LONG) ? 4u : ((lnt >= L_WORD) ? 2u : 1u);
uint32 i;
for (i = 0; i < nbytes; i++) {
    uint32 off = (reg + i) & 0xFFu;
    uint8 b = (uint8) ((val >> (i * 8u)) & 0xFFu);
    if (off < 0x04u) continue;                          /* Vendor/Device ID RO */
    if (off >= 0x08u && off <= 0x0Bu) continue;         /* Rev/ProgIF/Class RO */
    if (off == 0x0Eu) continue;                         /* Header Type RO */
    if (ro_lo <= ro_hi && off >= ro_lo && off <= ro_hi) continue;
    cfg[off] = b;
    }
}

t_bool alpha_cia_dma_trans (const uint32 *w_base, const uint32 *w_mask,
                            const uint32 *t_base, uint32 pci_addr,
                            t_uint64 *phys_addr)
{
uint32 w;
for (w = 0; w < 4u; w++) {
    uint32 wsba = w_base[w];
    uint32 wmask = (w_mask[w] & 0xFFF00000u) | 0xFFFFFu;
    uint32 tba = t_base[w];
    if (!(wsba & 1u)) continue;
    if ((pci_addr & ~wmask) == (wsba & ~wmask & 0xFFF00000u)) {
        if (wsba & 2u) {
            /* Scatter-Gather: T_BASE<31:8> << 2 = PA<33:10> of 1 KB-aligned SG PTE table */
            t_uint64 sg_base = ((t_uint64) (tba & 0xFFFFFF00u)) << 2;
            uint32 vpn = (pci_addr & wmask) >> 13;
            t_uint64 pte_pa = (sg_base + (((t_uint64) vpn) << 3)) & PA_MASK;
            if (ADDR_IS_MEM (pte_pa)) {
                t_uint64 pte = M[pte_pa >> 3];
                if (pte & 1ULL) {
                    *phys_addr = (((pte >> 1) & 0x7FFFFFFFULL) << 13) | (pci_addr & 0x1FFFULL);
                    return TRUE;
                    }
                }
            return FALSE;
            }
        /* Direct-mapped window: T_BASE<31:18> << 2 supplies PA<33:20> [CIAHRM] */
        *phys_addr = ((((t_uint64) (tba & 0xFFFC0000u)) << 2) |
                      ((t_uint64) (pci_addr & wmask))) & PA_MASK;
        return TRUE;
        }
    }
if (ADDR_IS_MEM ((t_uint64) pci_addr)) {
    *phys_addr = (t_uint64) pci_addr;
    return TRUE;
    }
return FALSE;
}

/* PERF [Little-Endian 64-bit: ARM64 + Linux x86_64]: Page-chunked 8 KB PCI/SG DMA
   with direct memcpy in little-endian mode and byte-wise fallback otherwise;
   DMA writes invalidate cached instruction pages and JIT blocks. */
t_bool alpha_dma_rd_pages (alpha_dma_trans_fn trans_fn, uint32 pci_addr,
                           uint8 *buf, uint32 len, DEVICE *dbg_dev,
                           uint32 dbg_flag)
{
uint32 pos = 0;
while (pos < len) {
    t_uint64 pa = 0;
    uint32 page_rem = 0x2000u - ((pci_addr + pos) & 0x1FFFu);
    uint32 chunk = ((len - pos) < page_rem) ? (len - pos) : page_rem;
    if (!trans_fn (pci_addr + pos, &pa) || !ADDR_IS_MEM (pa) ||
        ((t_uint64) chunk > (MEMSIZE - pa))) {
        if (dbg_dev && dbg_flag)
            sim_debug (dbg_flag, dbg_dev, "dma_rd FAIL pci=0x%08X len=%u\n",
                       pci_addr + pos, len);
        return FALSE;
        }
#if ALPHA_HOST_LITTLE_ENDIAN
    memcpy (buf + pos, (const uint8 *) M + pa, chunk);
#else
    {
        uint32 j;
        for (j = 0; j < chunk; j++)
            buf[pos + j] = (uint8) ReadPB (pa + j);
    }
#endif
    pos += chunk;
    }
return TRUE;
}

t_bool alpha_dma_wr_pages (alpha_dma_trans_fn trans_fn, uint32 pci_addr,
                           const uint8 *buf, uint32 len, DEVICE *dbg_dev,
                           uint32 dbg_flag)
{
uint32 pos = 0;
while (pos < len) {
    t_uint64 pa = 0;
    uint32 page_rem = 0x2000u - ((pci_addr + pos) & 0x1FFFu);
    uint32 chunk = ((len - pos) < page_rem) ? (len - pos) : page_rem;
    if (!trans_fn (pci_addr + pos, &pa) || !ADDR_IS_MEM (pa) ||
        ((t_uint64) chunk > (MEMSIZE - pa))) {
        if (dbg_dev && dbg_flag)
            sim_debug (dbg_flag, dbg_dev, "dma_wr FAIL pci=0x%08X len=%u\n",
                       pci_addr + pos, len);
        return FALSE;
        }
#if ALPHA_HOST_LITTLE_ENDIAN
    memcpy ((uint8 *) M + pa, buf + pos, chunk);
#else
    {
        uint32 j;
        for (j = 0; j < chunk; j++)
            WritePB (pa + j, buf[pos + j]);
    }
#endif
    alpha_ifetch_invalidate_phys (pa, (t_uint64) chunk);
    if (alpha_ncpus <= 1u) {
        extern uint32 lock_flag;
        lock_flag = 0u;                                 /* P2-10: DMA write breaks UP LL/SC */
        }
    pos += chunk;
    }
return TRUE;
}
