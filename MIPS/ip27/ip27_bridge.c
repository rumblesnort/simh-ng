/* ip27_bridge.c: SGI Bridge XIO-to-PCI ASIC (Widget 0xF, ID 0xC002)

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
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [SGI-SN0]     SGI Origin 2000/SN0 Bridge ASIC Programmer's Guide
     [OPENBSD-SGI] OpenBSD arch/sgi/xbow/xbridge.c (factual offsets only)

   SGI Bridge Big-Endian PCI Swizzle Contract ([SGI-SN0]):
     On big-endian MIPS SN0 hosts, PCI Type 0/1 configuration space and Device
     I/O windows present 32-bit little-endian PCI words directly, while sub-word
     accesses apply address lane swizzling:
       - byte access (width 1):     addr ^= 3
       - halfword access (width 2): addr ^= 2
       - word access (width 4):     unswizzled (32-bit LE value mapped to MIPS)
     This keeps PCI config headers (Vendor/Device ID, BARs) and little-endian
     device registers clean without per-driver double-swapping.
*/

#include "ip27_defs.h"
#include <string.h>

typedef struct {
    uint32 wid_stat;
    uint32 wid_control;
    uint32 wid_int_upper;
    uint32 wid_int_lower;
    uint32 int_status;
    uint32 int_enable;
    uint32 int_mode;
    uint32 int_device;
    uint32 int_host[8];
    uint32 device[8];
    uint64_t ate[BRIDGE_ATE_RAM_COUNT];
} IP27_BRIDGE_STATE;

static IP27_BRIDGE_STATE br;

void ip27_bridge_reset(void)
{
    uint32 i;
    memset(&br, 0, sizeof(br));
    br.wid_stat = 0x00000000u;
    br.wid_control = 0x00000000u;
    for (i = 0; i < 8u; i++) {
        br.device[i] = 0x00200000u;
        br.int_host[i] = i;
    }
}

static uint32 bridge_swizzle_addr(uint32 off, uint32 width)
{
    if (width == 1u)
        return off ^ 3u;
    if (width == 2u)
        return off ^ 2u;
    return off;
}

static uint32 pci_cfg_read32(uint32 dev, uint32 reg)
{
    reg &= ~3u;
    switch (dev) {
    case IP27_PCI_DEV_ISP0:
        return ip27_isp_pci_cfg_read(0u, reg);
    case IP27_PCI_DEV_ISP1:
        return ip27_isp_pci_cfg_read(1u, reg);
    case IP27_PCI_DEV_IOC3:
        return ip27_ioc3_pci_cfg_read(reg);
    default:
        return 0xFFFFFFFFu;
    }
}

static void pci_cfg_write32(uint32 dev, uint32 reg, uint32 val)
{
    reg &= ~3u;
    switch (dev) {
    case IP27_PCI_DEV_ISP0:
        ip27_isp_pci_cfg_write(0u, reg, val);
        break;
    case IP27_PCI_DEV_ISP1:
        ip27_isp_pci_cfg_write(1u, reg, val);
        break;
    case IP27_PCI_DEV_IOC3:
        ip27_ioc3_pci_cfg_write(reg, val);
        break;
    default:
        break;
    }
}

static void bridge_eval_irq(void)
{
    uint32 active = br.int_status & br.int_enable;
    uint32 i;
    /* P2-3: OR all PCI sources sharing the same Hub vector before set/clr */
    uint64_t assert_lo = 0ULL, assert_hi = 0ULL;
    uint64_t seen_lo = 0ULL, seen_hi = 0ULL;
    for (i = 0; i < 8u; i++) {
        uint32 hub_bit = br.int_host[i] & 0x7Fu;
        if (hub_bit < 64u) {
            seen_lo |= (1ULL << hub_bit);
            if (active & (1u << i))
                assert_lo |= (1ULL << hub_bit);
        } else {
            seen_hi |= (1ULL << (hub_bit - 64u));
            if (active & (1u << i))
                assert_hi |= (1ULL << (hub_bit - 64u));
        }
    }
    for (i = 0; i < 64u; i++) {
        if (seen_lo & (1ULL << i)) {
            if (assert_lo & (1ULL << i)) ip27_hub_irq_set(i);
            else                         ip27_hub_irq_clr(i);
        }
        if (seen_hi & (1ULL << i)) {
            if (assert_hi & (1ULL << i)) ip27_hub_irq_set(64u + i);
            else                         ip27_hub_irq_clr(64u + i);
        }
    }
}

void ip27_bridge_pci_irq(uint32 pci_dev, t_bool assert)
{
    if (pci_dev >= 8u)
        return;
    if (assert)
        br.int_status |= (1u << pci_dev);
    else
        br.int_status &= ~(1u << pci_dev);
    bridge_eval_irq();
}

static t_uint64 bridge_xlate_dma(uint32 pci_addr)
{
    /* [SGI-SN0] Direct-mapped window at 0x80000000 -> RAM PA 0x0. */
    if (pci_addr >= BRIDGE_DIRECT_DMA_BASE)
        return (t_uint64)(pci_addr - BRIDGE_DIRECT_DMA_BASE);
    /* Page-mapped via Bridge ATE RAM (16 KB pages, 0x00000000..). */
    {
        uint32 idx = (pci_addr >> 14) & (BRIDGE_ATE_RAM_COUNT - 1u);
        uint64_t ate = br.ate[idx];
        if (ate & 1ULL) {
            uint64_t base = ate & ~0x3FFFULL;
            return (base & IP27_PA_ADDR_MASK) | (pci_addr & 0x3FFFULL);
        }
    }
    /* Stage 1-3 fallback: identity-map low physical RAM addresses */
    return (t_uint64)pci_addr;
}

t_bool ip27_bridge_dma_rd(uint32 pci_addr, uint8 *buf, uint32 len)
{
    t_uint64 pa = bridge_xlate_dma(pci_addr);
    uint8 *hp = ip27_dma_ram_ptr(pa, len);
    if (hp == NULL)
        return FALSE;
    memcpy(buf, hp, len);
    return TRUE;
}

t_bool ip27_bridge_dma_wr(uint32 pci_addr, const uint8 *buf, uint32 len)
{
    t_uint64 pa = bridge_xlate_dma(pci_addr);
    uint8 *hp = ip27_dma_ram_ptr(pa, len);
    if (hp == NULL)
        return FALSE;
    memcpy(hp, buf, len);
    /* Atomic SMC invalidation before DMA completion IRQ */
    mips_ifetch_invalidate_phys(pa, (t_uint64)len);
    return TRUE;
}

uint32 ip27_bridge_read(uint32 off, uint32 width)
{
    uint32 isp0_base = ip27_isp_mmio_base(0u);
    uint32 isp1_base = ip27_isp_mmio_base(1u);
    uint32 ioc3_base = ip27_ioc3_mmio_base();

    if (off >= BRIDGE_PCI_CFG_BASE && off < BRIDGE_PCI_CFG_END) {
        uint32 rel = off - BRIDGE_PCI_CFG_BASE;
        uint32 dev = (rel >> 12) & 7u;
        uint32 reg = bridge_swizzle_addr(rel & 0xFFFu, width);
        uint32 w = pci_cfg_read32(dev, reg & ~3u);
        uint32 sh = (reg & 3u) * 8u;
        if (width == 1u) return (w >> sh) & 0xFFu;
        if (width == 2u) return (w >> sh) & 0xFFFFu;
        return w;
    }

    if (isp0_base != 0u && off >= isp0_base && off < isp0_base + IP27_ISP0_MMIO_SIZE)
        return ip27_isp_read(0u, bridge_swizzle_addr(off - isp0_base, width), width);
    if (isp1_base != 0u && off >= isp1_base && off < isp1_base + IP27_ISP1_MMIO_SIZE)
        return ip27_isp_read(1u, bridge_swizzle_addr(off - isp1_base, width), width);
    if (ioc3_base != 0u && off >= ioc3_base && off < ioc3_base + IP27_IOC3_MMIO_SIZE)
        return ip27_ioc3_read(bridge_swizzle_addr(off - ioc3_base, width), width);

    if (off >= BRIDGE_ATE_RAM_BASE && off < BRIDGE_ATE_RAM_BASE + (BRIDGE_ATE_RAM_COUNT * 8u)) {
        uint32 idx = (off - BRIDGE_ATE_RAM_BASE) / 8u;
        uint64_t ate = br.ate[idx];
        return (off & 4u) ? (uint32)(ate & 0xFFFFFFFFULL) : (uint32)(ate >> 32);
    }

    /* P1-1: Bridge registers are 64-bit BE doublewords with 32-bit payload at +4 */
    if (width == 8u) {
        off |= 4u;
        width = 4u;
    }

    switch (off & ~3u) {
    case BRIDGE_WID_ID & ~3u:          return BRIDGE_WID_ID_VAL;
    case BRIDGE_WID_STAT & ~3u:        return br.wid_stat;
    case BRIDGE_WID_CONTROL & ~3u:     return br.wid_control;
    case BRIDGE_WID_INT_UPPER & ~3u:   return br.wid_int_upper;
    case BRIDGE_WID_INT_LOWER & ~3u:   return br.wid_int_lower;
    case BRIDGE_INT_STATUS & ~3u:      return br.int_status;
    case BRIDGE_INT_ENABLE & ~3u:      return br.int_enable;
    case BRIDGE_INT_MODE & ~3u:        return br.int_mode;
    case BRIDGE_INT_DEVICE & ~3u:      return br.int_device;
    default:
        if (off >= BRIDGE_INT_HOST_BASE && off < BRIDGE_INT_HOST_BASE + 64u)
            return br.int_host[(off - BRIDGE_INT_HOST_BASE) >> 3];
        if (off >= BRIDGE_DEVICE_BASE && off < BRIDGE_DEVICE_BASE + 64u)
            return br.device[(off - BRIDGE_DEVICE_BASE) >> 3];
        return 0u;
    }
}

void ip27_bridge_write(uint32 off, uint32 width, uint32 val)
{
    uint32 isp0_base = ip27_isp_mmio_base(0u);
    uint32 isp1_base = ip27_isp_mmio_base(1u);
    uint32 ioc3_base = ip27_ioc3_mmio_base();

    if (off >= BRIDGE_PCI_CFG_BASE && off < BRIDGE_PCI_CFG_END) {
        uint32 rel = off - BRIDGE_PCI_CFG_BASE;
        uint32 dev = (rel >> 12) & 7u;
        uint32 reg = bridge_swizzle_addr(rel & 0xFFFu, width);
        if (width == 4u) {
            pci_cfg_write32(dev, reg & ~3u, val);
        } else {
            uint32 cur = pci_cfg_read32(dev, reg & ~3u);
            uint32 sh = (reg & 3u) * 8u;
            uint32 mask = (width == 1u) ? (0xFFu << sh) : (0xFFFFu << sh);
            cur = (cur & ~mask) | ((val << sh) & mask);
            pci_cfg_write32(dev, reg & ~3u, cur);
        }
        return;
    }

    if (isp0_base != 0u && off >= isp0_base && off < isp0_base + IP27_ISP0_MMIO_SIZE) {
        ip27_isp_write(0u, bridge_swizzle_addr(off - isp0_base, width), width, val);
        return;
    }
    if (isp1_base != 0u && off >= isp1_base && off < isp1_base + IP27_ISP1_MMIO_SIZE) {
        ip27_isp_write(1u, bridge_swizzle_addr(off - isp1_base, width), width, val);
        return;
    }
    if (ioc3_base != 0u && off >= ioc3_base && off < ioc3_base + IP27_IOC3_MMIO_SIZE) {
        ip27_ioc3_write(bridge_swizzle_addr(off - ioc3_base, width), width, val);
        return;
    }

    if (off >= BRIDGE_ATE_RAM_BASE && off < BRIDGE_ATE_RAM_BASE + (BRIDGE_ATE_RAM_COUNT * 8u)) {
        uint32 idx = (off - BRIDGE_ATE_RAM_BASE) / 8u;
        if (off & 4u)
            br.ate[idx] = (br.ate[idx] & 0xFFFFFFFF00000000ULL) | (uint64_t)val;
        else
            br.ate[idx] = (br.ate[idx] & 0x00000000FFFFFFFFULL) | ((uint64_t)val << 32);
        return;
    }

    if (width == 8u) {
        off |= 4u;
        width = 4u;
    }

    switch (off & ~3u) {
    case BRIDGE_WID_CONTROL & ~3u:   br.wid_control = val; break;
    case BRIDGE_WID_INT_UPPER & ~3u: br.wid_int_upper = val; break;
    case BRIDGE_WID_INT_LOWER & ~3u: br.wid_int_lower = val; break;
    case BRIDGE_INT_ENABLE & ~3u:    br.int_enable = val; bridge_eval_irq(); break;
    case BRIDGE_INT_RST_STAT & ~3u:  br.int_status &= ~val; bridge_eval_irq(); break;
    case BRIDGE_INT_MODE & ~3u:      br.int_mode = val; break;
    case BRIDGE_INT_DEVICE & ~3u:    br.int_device = val; break;
    default:
        if (off >= BRIDGE_INT_HOST_BASE && off < BRIDGE_INT_HOST_BASE + 64u)
            br.int_host[(off - BRIDGE_INT_HOST_BASE) >> 3] = val;
        else if (off >= BRIDGE_DEVICE_BASE && off < BRIDGE_DEVICE_BASE + 64u)
            br.device[(off - BRIDGE_DEVICE_BASE) >> 3] = val;
        break;
    }
}
