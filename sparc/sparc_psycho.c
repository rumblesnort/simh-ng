/* sparc_psycho.c: Shared Sun Psycho (108e:8000) UPA-to-PCI bridge core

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

#include <time.h>
#include "sparc_psycho.h"
#include "sparc_jit.h"
#include <string.h>

#if SPARC_HAS_PTHREAD
#include <pthread.h>
/* Leaf mutex strictly below sparc_intr_mtx; protects iommu_tlb[], rr, gen, and TSB reads. */
static pthread_mutex_t psycho_iommu_mtx = PTHREAD_MUTEX_INITIALIZER;
static void psycho_iommu_lock(void)   { pthread_mutex_lock(&psycho_iommu_mtx); }
static void psycho_iommu_unlock(void) { pthread_mutex_unlock(&psycho_iommu_mtx); }
#else
static void psycho_iommu_lock(void)   {}
static void psycho_iommu_unlock(void) {}
#endif

static uint64_t rd_be64_ram(t_uint64 pa)
{
    if (!sparc_mem || pa > sparc_mem_size || 8u > sparc_mem_size - pa)
        return 0ULL;
    if ((pa & 7ULL) == 0ULL) {
        uint64_t raw = __atomic_load_n((const uint64_t *)(sparc_mem + pa), __ATOMIC_ACQUIRE);
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        return __builtin_bswap64(raw);
#else
        return raw;
#endif
    }
    {
        uint64_t v = 0ULL;
        uint32 i;
        for (i = 0u; i < 8u; i++)
            v = (v << 8) | (uint64_t)sparc_mem[pa + i];
        return v;
    }
}

void sparc_psycho_init(SPARC_PSYCHO_BUS *bus)
{
    static const uint8 mids[PSYCHO_MAX_CONTROLLERS] = {
        PSYCHO_MID_0, PSYCHO_MID_1, PSYCHO_MID_2
    };
    uint32 i;

    if (!bus)
        return;
    memset(bus, 0, sizeof(*bus));
    bus->num_active = 1u; /* Psycho 0 (UPA MID 0x1f) active by default; 1/2 scaffolded */
    for (i = 0u; i < PSYCHO_MAX_CONTROLLERS; i++) {
        SPARC_PSYCHO *p = &bus->ctrl[i];
        p->present = (i == 0u) ? TRUE : FALSE;
        p->mid = mids[i];
        p->ino_base = (uint32)mids[i] << 6;
        if (i == 0u) {
            p->pbm_base = PSYCHO_PHYS_PBM_BASE;
            p->cfg_base = PSYCHO_PHYS_PCI_CFG;
            p->io_base[0] = PSYCHO_PHYS_PBMA_IO;
            p->io_base[1] = PSYCHO_PHYS_PBMB_IO;
            p->mem_base[0] = PSYCHO_PHYS_PBMA_MEM;
            p->mem_base[1] = PSYCHO_PHYS_PBMB_MEM;
        }
        /* [PSYCHO] GCSR (0x0010): bits 55:51 = MID, bits 50:46 = IGN (0x1F -> 0x7C0) */
        p->ctrl = ((t_uint64)mids[i] << 51) | ((t_uint64)mids[i] << 46);
        p->pbma_ctrl = 0x0000000000000001ULL;
        p->pbmb_ctrl = 0x0000000000000001ULL;
        {
            uint32 s;
            for (s = 0u; s < PSYCHO_IMR_SLOTS; s++)
                p->imr[s] = (t_uint64)(p->ino_base | s);
        }
    }
}

void sparc_psycho_reset(SPARC_PSYCHO_BUS *bus)
{
    uint32 i;
    if (!bus)
        return;
    for (i = 0u; i < PSYCHO_MAX_CONTROLLERS; i++) {
        SPARC_PSYCHO *p = &bus->ctrl[i];
        p->iommu_ctrl = 0ULL;
        p->iommu_tsb = 0ULL;
        psycho_iommu_lock();
        p->iommu_tlb_gen++;
        p->iommu_tlb_rr = 0u;
        memset(p->iommu_tlb, 0, sizeof(p->iommu_tlb));
        psycho_iommu_unlock();
        memset(p->imr, 0, sizeof(p->imr));
        {
            uint32 s;
            for (s = 0u; s < PSYCHO_IMR_SLOTS; s++)
                p->imr[s] = (t_uint64)(p->ino_base | s);
        }
        memset(p->icr, 0, sizeof(p->icr));
        p->irq_level_mask = 0ULL;
        memset(p->irq_pending, 0, sizeof(p->irq_pending));
        p->ctrl = ((t_uint64)p->mid << 51) | ((t_uint64)p->mid << 46);
        p->pbma_ctrl = 0x0000000000000001ULL;
        p->pbmb_ctrl = 0x0000000000000001ULL;
    }
}

t_uint64 sparc_psycho_pbm_read(SPARC_PSYCHO *p, uint32 off, uint32 size)
{
    (void)size;
    if (!p)
        return 0ULL;

    /* [PSYCHO] Control / IOMMU / STC registers */
    if (off == PSYCHO_REG_CTRL)
        return p->ctrl;
    if (off == PSYCHO_REG_IOMMU_CTRL)
        return p->iommu_ctrl;
    if (off == PSYCHO_REG_IOMMU_TSB)
        return p->iommu_tsb;
    if (off == PSYCHO_REG_IOMMU_FLUSH || off == PSYCHO_REG_STC_FLUSH ||
        off == PSYCHO_REG_PBMA_STC_FLUSH || off == PSYCHO_REG_PBMA_STC_SYNC ||
        off == PSYCHO_REG_PBMB_STC_FLUSH || off == PSYCHO_REG_PBMB_STC_SYNC)
        return 0ULL;
    if (off == PSYCHO_REG_PBMA_BASE)
        return p->pbma_ctrl;
    if (off == PSYCHO_REG_PBMB_BASE)
        return p->pbmb_ctrl;

    /* [PSYCHO] PCI IMR: 0x0C00..0x0C38 slot-grouped (4 pins/slot), 0x0C40..0x0DF8 direct */
    if (off >= PSYCHO_REG_PCI_IMR_BASE && off < 0x0C40u) {
        uint32 idx = ((off - PSYCHO_REG_PCI_IMR_BASE) >> 3) * 4u;
        return (idx < PSYCHO_PCI_IMR_SLOTS) ? p->imr[idx] : 0ULL;
    }
    if (off >= 0x0C40u && off < PSYCHO_REG_PCI_IMR_END) {
        uint32 idx = (off - PSYCHO_REG_PCI_IMR_BASE) >> 3;
        return (idx < PSYCHO_PCI_IMR_SLOTS) ? p->imr[idx] : 0ULL;
    }
    /* [PSYCHO] OBIO IMR (0x1000..0x10F8) -> slots 32..63 */
    if (off >= PSYCHO_REG_OBIO_IMR_BASE && off < PSYCHO_REG_OBIO_IMR_END) {
        uint32 idx = PSYCHO_PCI_IMR_SLOTS + ((off - PSYCHO_REG_OBIO_IMR_BASE) >> 3);
        return p->imr[idx];
    }
    /* [PSYCHO] PCI ICR (0x1400..0x15F8): 1:1 direct by INO (matches ultra5_io.c) */
    if (off >= PSYCHO_REG_PCI_ICR_BASE && off < PSYCHO_REG_PCI_ICR_END) {
        uint32 idx = (off - PSYCHO_REG_PCI_ICR_BASE) >> 3;
        return (idx < PSYCHO_PCI_IMR_SLOTS) ? (t_uint64)p->icr[idx] : 0ULL;
    }
    /* [PSYCHO] OBIO ICR (0x1800..0x18F8) -> slots 32..63 */
    if (off >= PSYCHO_REG_OBIO_ICR_BASE && off < PSYCHO_REG_OBIO_ICR_END) {
        uint32 idx = PSYCHO_PCI_IMR_SLOTS + ((off - PSYCHO_REG_OBIO_ICR_BASE) >> 3);
        return (t_uint64)p->icr[idx];
    }
    return 0ULL;
}

static uint32 psycho_imr_target_tid(const SPARC_PSYCHO *p, uint32 idx)
{
    uint32 tid = (uint32)((p->imr[idx] & PSYCHO_IMR_TID_MASK) >> PSYCHO_IMR_TID_SHIFT);
    if (tid >= sparc_ncpus || !sparc_vcpu_is_online(tid))
        return 0u;
    return tid;
}

static void psycho_mark_pending(SPARC_PSYCHO *p, uint32 idx, uint32 tid)
{
    p->irq_pending[idx] = TRUE;
    __atomic_store_n(&sparc_cpus[tid].ext_pending, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&sparc_cpus[tid].irq_dirty, 1u, __ATOMIC_RELEASE);
}

void sparc_psycho_pbm_write(SPARC_PSYCHO *p, uint32 off, uint32 size, t_uint64 val)
{
    (void)size;
    if (!p)
        return;

    if (off == PSYCHO_REG_CTRL) {
        p->ctrl = val;
        return;
    }
    if (off == PSYCHO_REG_IOMMU_CTRL) {
        psycho_iommu_lock();
        p->iommu_ctrl = val;
        p->iommu_tlb_gen++;
        psycho_iommu_unlock();
        return;
    }
    if (off == PSYCHO_REG_IOMMU_TSB) {
        psycho_iommu_lock();
        p->iommu_tsb = val;
        p->iommu_tlb_gen++;
        psycho_iommu_unlock();
        return;
    }
    if (off == PSYCHO_REG_IOMMU_FLUSH || off == PSYCHO_REG_STC_FLUSH) {
        /* [PSYCHO] 0x0210 = IOMMU flush, 0x0218 = IOMMU CTXFLUSH (bump IOTLB gen). */
        psycho_iommu_lock();
        p->iommu_tlb_gen++;
        psycho_iommu_unlock();
        return;
    }
    if (off == PSYCHO_REG_PBMA_STC_FLUSH || off == PSYCHO_REG_PBMB_STC_FLUSH) {
        return;
    }
    if (off == PSYCHO_REG_PBMA_STC_SYNC || off == PSYCHO_REG_PBMB_STC_SYNC) {
        /* [PSYCHO] 0x2810 / 0x4810 = FLUSHSYNC (0x2818/0x4818 are STC ctx flush, not sync PA). */
        t_uint64 sync_pa = val & ~0x7ULL;
        if (sparc_mem != NULL && sync_pa <= sparc_mem_size && 8ULL <= sparc_mem_size - sync_pa) {
            sparc_mem[sync_pa + 0u] = 0u; sparc_mem[sync_pa + 1u] = 0u;
            sparc_mem[sync_pa + 2u] = 0u; sparc_mem[sync_pa + 3u] = 0u;
            sparc_mem[sync_pa + 4u] = 0u; sparc_mem[sync_pa + 5u] = 0u;
            sparc_mem[sync_pa + 6u] = 0u; sparc_mem[sync_pa + 7u] = 1u;
            sparc_jit_invalidate_phys(sync_pa, 8u);
        }
        return;
    }
    if (off == PSYCHO_REG_PBMA_BASE) {
        p->pbma_ctrl = val;
        return;
    }
    if (off == PSYCHO_REG_PBMB_BASE) {
        p->pbmb_ctrl = val;
        return;
    }

    if (off >= PSYCHO_REG_PCI_IMR_BASE && off < 0x0C40u) {
        uint32 base = ((off - PSYCHO_REG_PCI_IMR_BASE) >> 3) * 4u;
        uint32 k;
        uint32 wake_mask = 0u;
        sparc_intr_lock();
        for (k = 0u; k < 4u && (base + k) < PSYCHO_PCI_IMR_SLOTS; k++) {
            p->imr[base + k] = val;
            if ((val & PSYCHO_IMR_VALID) && ((p->irq_level_mask >> (base + k)) & 1ULL)) {
                uint32 tid = psycho_imr_target_tid(p, base + k);
                psycho_mark_pending(p, base + k, tid);
                wake_mask |= (1u << tid);
            }
        }
        sparc_intr_unlock();
        for (k = 0u; k < SPARC_MAX_CPUS; k++) {
            if (wake_mask & (1u << k))
                sparc_vcpu_wake(&sparc_cpus[k]);
        }
        return;
    }
    if (off >= 0x0C40u && off < PSYCHO_REG_PCI_IMR_END) {
        uint32 idx = (off - PSYCHO_REG_PCI_IMR_BASE) >> 3;
        if (idx < PSYCHO_PCI_IMR_SLOTS) {
            t_bool do_wake = FALSE;
            uint32 tid = 0u;
            sparc_intr_lock();
            p->imr[idx] = val;
            if ((val & PSYCHO_IMR_VALID) && ((p->irq_level_mask >> idx) & 1ULL)) {
                tid = psycho_imr_target_tid(p, idx);
                psycho_mark_pending(p, idx, tid);
                do_wake = TRUE;
            }
            sparc_intr_unlock();
            if (do_wake)
                sparc_vcpu_wake(&sparc_cpus[tid]);
        }
        return;
    }
    if (off >= PSYCHO_REG_OBIO_IMR_BASE && off < PSYCHO_REG_OBIO_IMR_END) {
        uint32 idx = PSYCHO_PCI_IMR_SLOTS + ((off - PSYCHO_REG_OBIO_IMR_BASE) >> 3);
        t_bool do_wake = FALSE;
        uint32 tid = 0u;
        sparc_intr_lock();
        p->imr[idx] = val;
        if ((val & PSYCHO_IMR_VALID) && ((p->irq_level_mask >> idx) & 1ULL)) {
            tid = psycho_imr_target_tid(p, idx);
            psycho_mark_pending(p, idx, tid);
            do_wake = TRUE;
        }
        sparc_intr_unlock();
        if (do_wake)
            sparc_vcpu_wake(&sparc_cpus[tid]);
        return;
    }
    if (off >= PSYCHO_REG_PCI_ICR_BASE && off < PSYCHO_REG_PCI_ICR_END) {
        uint32 idx = (off - PSYCHO_REG_PCI_ICR_BASE) >> 3;
        if (idx < PSYCHO_PCI_IMR_SLOTS && (val & 3ULL) == 0ULL) {
            t_bool do_wake = FALSE;
            uint32 tid = 0u;
            sparc_intr_lock();
            p->icr[idx] = PSYCHO_ICR_IDLE;
            p->irq_pending[idx] = FALSE;
            if ((p->imr[idx] & PSYCHO_IMR_VALID) && ((p->irq_level_mask >> idx) & 1ULL)) {
                tid = psycho_imr_target_tid(p, idx);
                psycho_mark_pending(p, idx, tid);
                do_wake = TRUE;
            }
            sparc_intr_unlock();
            if (do_wake)
                sparc_vcpu_wake(&sparc_cpus[tid]);
        }
        return;
    }
    if (off >= PSYCHO_REG_OBIO_ICR_BASE && off < PSYCHO_REG_OBIO_ICR_END) {
        uint32 idx = PSYCHO_PCI_IMR_SLOTS + ((off - PSYCHO_REG_OBIO_ICR_BASE) >> 3);
        if ((val & 3ULL) == 0ULL) {
            t_bool do_wake = FALSE;
            uint32 tid = 0u;
            sparc_intr_lock();
            p->icr[idx] = PSYCHO_ICR_IDLE;
            p->irq_pending[idx] = FALSE;
            if ((p->imr[idx] & PSYCHO_IMR_VALID) && ((p->irq_level_mask >> idx) & 1ULL)) {
                tid = psycho_imr_target_tid(p, idx);
                psycho_mark_pending(p, idx, tid);
                do_wake = TRUE;
            }
            sparc_intr_unlock();
            if (do_wake)
                sparc_vcpu_wake(&sparc_cpus[tid]);
        }
        return;
    }
}

uint32 sparc_psycho_route_ino(uint32 pci_bus, uint32 pci_dev, uint32 pin)
{
    uint32 p0 = (pin >= 1u && pin <= 4u) ? (pin - 1u) : 0u;
    /* [PSYCHO] / [E450SM] Swizzle PCI INTA..INTD into Psycho 0 INOs 0x00..0x1F */
    if (pci_bus == PSYCHO_BUS_PBMA)
        return ((pci_dev * 4u) + p0) & 0x0Fu;
    return (0x10u + (((pci_dev * 4u) + p0) & 0x0Fu));
}

void sparc_psycho_set_irq(SPARC_PSYCHO *p, uint32 ino, t_bool level)
{
    uint32 idx = ino & 0x3Fu;
    t_bool do_wake = FALSE;
    uint32 tid = 0u;
    if (!p)
        return;
    sparc_intr_lock();
    if (level) {
        p->irq_level_mask |= (1ULL << idx);
        if ((p->imr[idx] & PSYCHO_IMR_VALID) && p->icr[idx] == PSYCHO_ICR_IDLE) {
            tid = psycho_imr_target_tid(p, idx);
            psycho_mark_pending(p, idx, tid);
            do_wake = TRUE;
        }
    } else {
        p->irq_level_mask &= ~(1ULL << idx);
        p->irq_pending[idx] = FALSE;
    }
    sparc_intr_unlock();
    if (do_wake)
        sparc_vcpu_wake(&sparc_cpus[tid]);
}

t_bool sparc_psycho_has_pending_irq(const SPARC_PSYCHO *p)
{
    uint32 i;
    t_bool any = FALSE;
    if (!p)
        return FALSE;
    sparc_intr_lock();
    for (i = 0u; i < PSYCHO_IMR_SLOTS; i++) {
        if (p->irq_pending[i] && (p->imr[i] & PSYCHO_IMR_VALID) && p->icr[i] == PSYCHO_ICR_IDLE) {
            any = TRUE;
            break;
        }
    }
    sparc_intr_unlock();
    return any;
}

t_bool sparc_psycho_deliver_pending(SPARC_PSYCHO *p, SPARC_CPU *cpu)
{
    uint32 i;
    t_bool delivered = FALSE;
    t_bool any_more = FALSE;
    if (!p || !cpu)
        return FALSE;
    /* Fast-path early-out when no external IRQ targets this vCPU (Perf-3). */
    if (!__atomic_load_n(&cpu->ext_pending, __ATOMIC_ACQUIRE))
        return FALSE;
    sparc_intr_lock();
    if (cpu->intr_rx_reg & (1ULL << 5)) { /* [US12] BUSY: wait for guest to ack */
        sparc_intr_unlock();
        return FALSE;
    }
    for (i = 0u; i < PSYCHO_IMR_SLOTS; i++) {
        if (!p->irq_pending[i])
            continue;
        if (!(p->imr[i] & PSYCHO_IMR_VALID) || p->icr[i] != PSYCHO_ICR_IDLE)
            continue;
        /* [PSYCHO] Route mondo strictly to target IMR TID (fallback CPU 0 if offline). */
        if (psycho_imr_target_tid(p, i) != cpu->upa_mid)
            continue;
        if (!delivered) {
            p->irq_pending[i] = FALSE;
            p->icr[i] = PSYCHO_ICR_PENDING;
            cpu->intr_data[0] = (t_uint64)(p->ino_base | i);
            cpu->intr_data[1] = 0ULL;
            cpu->intr_data[2] = 0ULL;
            cpu->intr_rx_reg |= (1ULL << 5); /* [US12] BUSY */
            delivered = TRUE;
        } else {
            any_more = TRUE;
            break;
        }
    }
    if (!any_more)
        __atomic_store_n(&cpu->ext_pending, 0u, __ATOMIC_RELEASE);
    sparc_intr_unlock();
    return delivered;
}

t_bool sparc_psycho_iommu_translate(SPARC_PSYCHO *p, t_uint64 dma_addr, t_uint64 *pa_out)
{
    t_uint64 ctrl, tsb_base, idx, tte, pbase;
    uint32 tsbsz, page_shift, i, ins;
    t_uint64 page_mask, vpn, tte_pa, pa;

    if (!p || !pa_out)
        return FALSE;

    psycho_iommu_lock();
    ctrl = p->iommu_ctrl;
    if (!(ctrl & 1ULL)) {
        t_uint64 bypass_pa = dma_addr & 0xFFFFFFFFULL;
        psycho_iommu_unlock();
        if (bypass_pa >= sparc_mem_size)
            return FALSE;
        *pa_out = bypass_pa;
        return TRUE;
    }

    /* [PSYCHO] Bit 16..18 = TSB_SIZE (1K..128K entries); bit 2 = TBW_SIZE (0=8K, 1=64K). */
    tsbsz = (uint32)((ctrl >> 16) & 7ULL);
    page_shift = (ctrl & 4ULL) ? 16u : 13u;
    page_mask = (1ULL << page_shift) - 1ULL;
    vpn = dma_addr >> page_shift;

    for (i = 0u; i < PSYCHO_IOMMU_TLB_SIZE; i++) {
        if (p->iommu_tlb[i].valid &&
            p->iommu_tlb[i].gen == p->iommu_tlb_gen &&
            p->iommu_tlb[i].vpn == vpn &&
            p->iommu_tlb[i].page_shift == page_shift) {
            pa = p->iommu_tlb[i].pbase | (dma_addr & page_mask);
            psycho_iommu_unlock();
            if (pa >= sparc_mem_size)
                return FALSE;
            *pa_out = pa;
            return TRUE;
        }
    }

    tsb_base = p->iommu_tsb & ~0x1FFFULL;
    idx = vpn & ((1024ULL << tsbsz) - 1ULL);
    tte_pa = tsb_base + (idx << 3);
    if (!sparc_mem || tte_pa > sparc_mem_size || 8ULL > sparc_mem_size - tte_pa) {
        psycho_iommu_unlock();
        return FALSE;
    }
    tte = rd_be64_ram(tte_pa);
    if (!(tte & (1ULL << 63))) {
        psycho_iommu_unlock();
        return FALSE;
    }
    pbase = tte & 0x000001FFFFFFE000ULL & ~page_mask;
    pa = pbase | (dma_addr & page_mask);
    if (pa >= sparc_mem_size) {
        psycho_iommu_unlock();
        return FALSE;
    }

    ins = p->iommu_tlb_rr & PSYCHO_IOMMU_TLB_MASK;
    p->iommu_tlb_rr = (p->iommu_tlb_rr + 1u) & PSYCHO_IOMMU_TLB_MASK;
    p->iommu_tlb[ins].vpn = vpn;
    p->iommu_tlb[ins].pbase = pbase;
    p->iommu_tlb[ins].gen = p->iommu_tlb_gen;
    p->iommu_tlb[ins].page_shift = (uint8)page_shift;
    p->iommu_tlb[ins].valid = 1u;
    psycho_iommu_unlock();

    *pa_out = pa;
    return TRUE;
}

t_bool sparc_psycho_dma_copy_to_guest(SPARC_PSYCHO *p, uint32 dma_addr,
                                      const uint8 *src, uint32 len)
{
    uint32 done = 0u;
    uint32 page_sz = (p && (p->iommu_ctrl & 4ULL)) ? 65536u : 8192u;
    t_uint64 page_mask = (t_uint64)(page_sz - 1u);
    if (!p || !src || !sparc_mem)
        return FALSE;
    while (done < len) {
        t_uint64 cur_dva = (t_uint64)dma_addr + (t_uint64)done;
        t_uint64 pa = 0ULL;
        uint32 chunk = page_sz - (uint32)(cur_dva & page_mask);
        if (chunk > len - done)
            chunk = len - done;
        if (!sparc_psycho_iommu_translate(p, cur_dva, &pa))
            return FALSE;
        if (pa > sparc_mem_size || (t_uint64)chunk > sparc_mem_size - pa)
            return FALSE;
        memcpy(sparc_mem + pa, src + done, chunk);
        sparc_jit_invalidate_phys(pa, chunk);
        done += chunk;
    }
    return TRUE;
}

t_bool sparc_psycho_dma_copy_from_guest(SPARC_PSYCHO *p, uint32 dma_addr,
                                        uint8 *dst, uint32 len)
{
    uint32 done = 0u;
    uint32 page_sz = (p && (p->iommu_ctrl & 4ULL)) ? 65536u : 8192u;
    t_uint64 page_mask = (t_uint64)(page_sz - 1u);
    if (!p || !dst || !sparc_mem)
        return FALSE;
    while (done < len) {
        t_uint64 cur_dva = (t_uint64)dma_addr + (t_uint64)done;
        t_uint64 pa = 0ULL;
        uint32 chunk = page_sz - (uint32)(cur_dva & page_mask);
        if (chunk > len - done)
            chunk = len - done;
        if (!sparc_psycho_iommu_translate(p, cur_dva, &pa))
            return FALSE;
        if (pa > sparc_mem_size || (t_uint64)chunk > sparc_mem_size - pa)
            return FALSE;
        memcpy(dst + done, sparc_mem + pa, chunk);
        done += chunk;
    }
    return TRUE;
}

uint32 sparc_psycho_cfg_rd(const uint8 cfg[256], uint32 reg, uint32 size)
{
    uint32 v = 0u, i;
    if (!cfg || reg >= 256u)
        return 0u;
    for (i = 0u; i < size && (reg + i) < 256u; i++)
        v |= ((uint32)cfg[reg + i]) << (i * 8u);
    return v;
}

void sparc_psycho_cfg_wr_bar(SPARC_PSYCHO_PCI_FN *fn, uint32 reg, uint32 size,
                             uint32 val, t_bool *bar_changed_out)
{
    uint32 bar_idx, old_v, new_v, i;
    t_uint64 mask, flags;

    if (bar_changed_out)
        *bar_changed_out = FALSE;
    if (!fn || reg < 0x10u || reg >= 0x28u || size != 4u)
        return;
    bar_idx = (reg - 0x10u) >> 2;
    mask = fn->bar_mask[bar_idx];
    if (mask == 0ULL)
        return;
    flags = mask & 0xFu;
    old_v = sparc_psycho_cfg_rd(fn->cfg, reg, 4u);
    new_v = (val & (uint32)(mask & ~0xFULL)) | (uint32)flags;
    for (i = 0u; i < 4u; i++)
        fn->cfg[reg + i] = (uint8)((new_v >> (i * 8u)) & 0xFFu);
    if (new_v != old_v && bar_changed_out)
        *bar_changed_out = TRUE;
}
