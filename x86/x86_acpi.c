/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_acpi.c: Clean-room ACPI 2.0c static table generator & AMD-8111 PM I/O
 * for the AMD Opteron K8 (SET MACHINE K8) board target.
 *
 * Generates valid, 8-bit modular checksummed ACPI 2.0c tables:
 *   - RSDP v2 (at 0xE0000)
 *   - RSDT (32-bit pointers) & XSDT (64-bit pointers)
 *   - FACP / FADT rev 3 (PM1a_EVT/CNT, PM_TMR, GPE0, SCI IRQ 9)
 *   - APIC / MADT (Local APICs, I/O APIC, ISOs)
 *   - SRAT (NUMA CPU & memory affinity, including >4 GB segment)
 *   - DSDT (minimal clean-room AML: \_S5 soft power-off & \_SB.PCI0 + _PRT)
 *
 * Architecture references:
 *   - [ACPI20]      ACPI Specification, Revision 2.0c (§5.2, §6.2, §19)
 *   - [AMD-8111]    AMD-8111 HyperTransport I/O Hub Data Sheet (24674)
 */

#include "x86_acpi.h"
#include <string.h>

typedef struct x86_acpi_state {
    uint16   pm1a_sts;
    uint16   pm1a_en;
    uint16   pm1a_cnt;
    uint32   gpe0_sts;
    uint32   gpe0_en;
    t_uint64 tmr_base_ns;
    t_bool   poweroff_req;
    t_uint64 table_base;
} X86_ACPI_STATE;

static X86_ACPI_STATE acpi;

static void wr16 (uint8 *p, uint16 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
}

static void wr32 (uint8 *p, uint32 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
}

static void wr64 (uint8 *p, t_uint64 v)
{
    wr32 (p, (uint32)(v & 0xFFFFFFFFULL));
    wr32 (p + 4, (uint32)((v >> 32) & 0xFFFFFFFFULL));
}

static uint8 acpi_sum8 (const uint8 *p, uint32 len)
{
    uint32 s = 0;
    for (uint32 i = 0; i < len; i++)
        s += p[i];
    return (uint8)(s & 0xFFu);
}

static void acpi_set_cksum (uint8 *tbl, uint32 len, uint32 ck_off)
{
    tbl[ck_off] = 0;
    uint8 s = acpi_sum8 (tbl, len);
    tbl[ck_off] = (uint8)((0u - (uint32)s) & 0xFFu);
}

/* [ACPI20] §5.2.6 System Description Table Header (36 bytes) */
static void acpi_fill_hdr (uint8 *h, const char sig[4], uint32 len, uint8 rev,
                           const char oem_tbl[8])
{
    memset (h, 0, 36);
    memcpy (h + 0, sig, 4);
    wr32 (h + 4, len);
    h[8] = rev;
    /* h[9] = checksum (filled after body) */
    memcpy (h + 10, "SIMHNG", 6);
    memcpy (h + 16, oem_tbl, 8);
    wr32 (h + 24, 1u);           /* OEM Revision */
    memcpy (h + 28, "SMHG", 4);  /* Creator ID */
    wr32 (h + 32, 1u);           /* Creator Revision */
}

/* [ACPI20] §5.2.3.1 Generic Address Structure (12 bytes) */
static void acpi_fill_gas (uint8 *g, uint8 space_id, uint8 bit_w,
                           uint8 bit_off, uint8 access_sz, t_uint64 addr)
{
    g[0] = space_id;    /* 0 = System Memory, 1 = System I/O */
    g[1] = bit_w;
    g[2] = bit_off;
    g[3] = access_sz;
    wr64 (g + 4, addr);
}

static void acpi_write_guest (uint32 paddr, const uint8 *src, uint32 len)
{
    if (!x86_sys.mem || paddr >= x86_sys.mem_size)
        return;
    if (paddr + len > x86_sys.mem_size)
        len = x86_sys.mem_size - paddr;
    memcpy (x86_sys.mem + paddr, src, len);
}

/*
 * Minimal clean-room AML DSDT [ACPI20] §19:
 *   Name(\_S5_, Package(4) { 5, 5, 0, 0 })
 *   Scope(\_SB_) {
 *     Device(PCI0) {
 *       Name(_HID, EisaId("PNP0A03"))
 *       Name(_ADR, 0)
 *       Name(_PRT, Package(4) { ... })
 *     }
 *   }
 */
static uint32 acpi_emit_dsdt (uint8 *buf)
{
    uint8 *body = buf + 36;
    uint32 n = 0;

    /* NameOp(0x08) "\_S5_" PackageOp(0x12) PkgLen NumElements(4) {5, 5, 0, 0} */
    body[n++] = 0x08;
    body[n++] = '_'; body[n++] = 'S'; body[n++] = '5'; body[n++] = '_';
    body[n++] = 0x12;   /* PackageOp */
    body[n++] = 0x0A;   /* PkgLength = 10 bytes (1+1+4*2) */
    body[n++] = 0x04;   /* NumElements = 4 */
    body[n++] = 0x0A; body[n++] = X86_ACPI_SLP_TYP_S5; /* SLP_TYPa = 5 */
    body[n++] = 0x0A; body[n++] = X86_ACPI_SLP_TYP_S5; /* SLP_TYPb = 5 */
    body[n++] = 0x0A; body[n++] = 0x00;                /* Reserved */
    body[n++] = 0x0A; body[n++] = 0x00;                /* Reserved */

    /* Scope(\_SB_) { Device(PCI0) { Name(_HID, 0x030AD041) Name(_ADR, 0) } } */
    uint8 pci_dev[40];
    uint32 pn = 0;
    /* Name(_HID, EisaId("PNP0A03")) => DWordPrefix(0x0C) 0x030AD041 */
    pci_dev[pn++] = 0x08;
    pci_dev[pn++] = '_'; pci_dev[pn++] = 'H'; pci_dev[pn++] = 'I'; pci_dev[pn++] = 'D';
    pci_dev[pn++] = 0x0C;
    wr32 (pci_dev + pn, 0x030AD041u); pn += 4;
    /* Name(_ADR, Zero) */
    pci_dev[pn++] = 0x08;
    pci_dev[pn++] = '_'; pci_dev[pn++] = 'A'; pci_dev[pn++] = 'D'; pci_dev[pn++] = 'R';
    pci_dev[pn++] = 0x00; /* ZeroOp */
    /* Name(_UID, Zero) */
    pci_dev[pn++] = 0x08;
    pci_dev[pn++] = '_'; pci_dev[pn++] = 'U'; pci_dev[pn++] = 'I'; pci_dev[pn++] = 'D';
    pci_dev[pn++] = 0x00; /* ZeroOp */

    /* Build dynamic _PRT entries for RTL8139 (0:3), MSER (0:mser), SYM (0:sym) */
    uint8 prt_entries[4 * 16];
    uint32 prt_n = 0;
    uint32 prt_count = 0;
    struct { uint32 dev; uint32 pin; uint32 irq; } routes[3];
    uint32 rc = 0;
    routes[rc].dev = 3u; routes[rc].pin = 0u; routes[rc].irq = x86_pci_route_irq (3u, 1u); rc++;
    if (x86_mser_is_enabled ()) {
        uint32 s = x86_mser_get_slot ();
        routes[rc].dev = s; routes[rc].pin = 0u; routes[rc].irq = x86_pci_route_irq (s, 1u); rc++;
    }
    if (x86_sym_is_enabled ()) {
        uint32 s = x86_sym_get_slot ();
        routes[rc].dev = s; routes[rc].pin = 0u; routes[rc].irq = x86_pci_route_irq (s, 1u); rc++;
    }
    for (uint32 i = 0; i < rc; i++) {
        /* Package(4) { (dev<<16)|0xFFFF, pin, Zero(0), gsi } */
        uint32 e_start = prt_n;
        prt_entries[prt_n++] = 0x12; /* PackageOp */
        prt_entries[prt_n++] = 0x00; /* PkgLength placeholder */
        prt_entries[prt_n++] = 0x04; /* NumElements */
        prt_entries[prt_n++] = 0x0C; /* DWordPrefix */
        wr32 (prt_entries + prt_n, (routes[i].dev << 16) | 0xFFFFu); prt_n += 4;
        prt_entries[prt_n++] = 0x0A; prt_entries[prt_n++] = (uint8)routes[i].pin;
        prt_entries[prt_n++] = 0x00; /* Source = Zero (global GSI) */
        prt_entries[prt_n++] = 0x0A; prt_entries[prt_n++] = (uint8)routes[i].irq;
        prt_entries[e_start + 1] = (uint8)(prt_n - (e_start + 1));
        prt_count++;
    }

    /* ScopeOp(0x10) PkgLen "\_SB_" DeviceOp(0x5B 0x82) PkgLen "PCI0" ... */
    uint32 prt_pkg_len = 1u + 1u + prt_n; /* PkgLen(1) + NumElem(1) + entries */
    uint32 dev_body_len = 4u + pn + 5u + 1u + prt_pkg_len; /* "PCI0"+pci_dev+"_PRT"+PackageOp+prt_pkg */
    uint32 scope_body_len = 4u + 2u + 1u + dev_body_len;   /* "_SB_"+DeviceOp+PkgLen+dev_body */

    /* Helper: encode 1- or 2-byte AML PkgLength (< 4096) */
    #define EMIT_PKGLEN(dst, off, body_sz) do { \
        uint32 _tot = (body_sz) + 1u; \
        if (_tot < 64u) { \
            (dst)[(off)++] = (uint8)_tot; \
        } else { \
            _tot = (body_sz) + 2u; \
            (dst)[(off)++] = (uint8)(0x40u | (_tot & 0x0Fu)); \
            (dst)[(off)++] = (uint8)((_tot >> 4) & 0xFFu); \
        } \
    } while (0)

    body[n++] = 0x10; /* ScopeOp */
    uint32 dev_hdr_extra = (dev_body_len + 1u < 64u) ? 0u : 1u;
    EMIT_PKGLEN (body, n, scope_body_len + dev_hdr_extra + ((prt_pkg_len + 1u < 64u) ? 0u : 1u));
    body[n++] = '_'; body[n++] = 'S'; body[n++] = 'B'; body[n++] = '_';

    body[n++] = 0x5B; body[n++] = 0x82; /* DeviceOp */
    EMIT_PKGLEN (body, n, dev_body_len + ((prt_pkg_len + 1u < 64u) ? 0u : 1u));
    body[n++] = 'P'; body[n++] = 'C'; body[n++] = 'I'; body[n++] = '0';
    memcpy (body + n, pci_dev, pn); n += pn;

    body[n++] = 0x08;
    body[n++] = '_'; body[n++] = 'P'; body[n++] = 'R'; body[n++] = 'T';
    body[n++] = 0x12; /* PackageOp */
    EMIT_PKGLEN (body, n, 1u + prt_n);
    body[n++] = (uint8)prt_count;
    memcpy (body + n, prt_entries, prt_n); n += prt_n;

    #undef EMIT_PKGLEN

    uint32 total = 36u + n;
    acpi_fill_hdr (buf, "DSDT", total, 2u, "K8DSDT  ");
    acpi_set_cksum (buf, total, 9u);
    return total;
}

void x86_acpi_reset (void)
{
    memset (&acpi, 0, sizeof (acpi));
    acpi.tmr_base_ns = x86_monotonic_ns ();
}

void x86_acpi_build_tables (void)
{
    if (x86_sys.machine != X86_MACH_K8 || !x86_sys.mem)
        return;

    /* Place ACPI 2.0 tables in top 64 KB of low RAM (below 4 GB & PCI hole) */
    uint32 low_ram = x86_sys.mem_size;
    if ((t_uint64)low_ram > X86_K8_PCI_HOLE_BASE)
        low_ram = (uint32)X86_K8_PCI_HOLE_BASE;
    if (low_ram < 0x00200000u)
        return;
    uint32 base = (low_ram - X86_ACPI_TABLE_SIZE) & ~0xFFFu;
    acpi.table_base = (t_uint64)base;

    uint8 buf[512];
    uint32 cur = base;

    /* 1. DSDT */
    uint32 dsdt_addr = cur;
    memset (buf, 0, sizeof (buf));
    uint32 dsdt_len = acpi_emit_dsdt (buf);
    acpi_write_guest (dsdt_addr, buf, dsdt_len);
    cur = (cur + dsdt_len + 15u) & ~15u;

    /* 2. FADT / FACP (ACPI 2.0c rev 3, 244 bytes) [ACPI20] §5.2.8 */
    uint32 fadt_addr = cur;
    uint32 fadt_len = 244u;
    memset (buf, 0, fadt_len);
    acpi_fill_hdr (buf, "FACP", fadt_len, 3u, "K8FADT  ");
    wr32 (buf + 40, dsdt_addr);                     /* DSDT (32-bit) */
    buf[45] = 0;                                    /* Preferred_PM_Profile = Unspecified */
    wr16 (buf + 46, 9u);                            /* SCI_INT = IRQ 9 */
    wr32 (buf + 48, 0u);                            /* SMI_CMD */
    wr32 (buf + 56, X86_ACPI_PM1A_STS);             /* PM1a_EVT_BLK */
    wr32 (buf + 64, X86_ACPI_PM1A_CNT);             /* PM1a_CNT_BLK */
    wr32 (buf + 76, X86_ACPI_PM_TMR);               /* PM_TMR_BLK */
    wr32 (buf + 80, X86_ACPI_GPE0_STS);             /* GPE0_BLK */
    buf[88] = 4u;                                   /* PM1_EVT_LEN */
    buf[89] = 2u;                                   /* PM1_CNT_LEN */
    buf[91] = 4u;                                   /* PM_TMR_LEN */
    buf[92] = 8u;                                   /* GPE0_BLK_LEN */
    wr16 (buf + 96, 101u);                          /* P_LVL2_LAT (disabled >= 101) */
    wr16 (buf + 98, 101u);                          /* P_LVL3_LAT (disabled >= 101) */
    wr16 (buf + 109, 0x0003u);                      /* IAPC_BOOT_ARCH: LEGACY_DEVICES | 8042 */
    wr32 (buf + 112, (1u << 5) | (1u << 4) | (1u << 1)); /* C1=1<<1, PWR_BTN=1<<4, SLP_BTN=1<<5 */
    wr64 (buf + 140, (t_uint64)dsdt_addr);          /* X_DSDT */
    acpi_fill_gas (buf + 148, 1u, 32u, 0u, 2u, X86_ACPI_PM1A_STS); /* X_PM1a_EVT_BLK */
    acpi_fill_gas (buf + 172, 1u, 16u, 0u, 2u, X86_ACPI_PM1A_CNT); /* X_PM1a_CNT_BLK */
    acpi_fill_gas (buf + 208, 1u, 32u, 0u, 3u, X86_ACPI_PM_TMR);   /* X_PM_TMR_BLK */
    acpi_fill_gas (buf + 220, 1u, 64u, 0u, 1u, X86_ACPI_GPE0_STS); /* X_GPE0_BLK */
    acpi_set_cksum (buf, fadt_len, 9u);
    acpi_write_guest (fadt_addr, buf, fadt_len);
    cur = (cur + fadt_len + 15u) & ~15u;

    /* 3. MADT / APIC [ACPI20] §5.2.11 */
    uint32 madt_addr = cur;
    memset (buf, 0, sizeof (buf));
    uint32 mn = 36u;
    wr32 (buf + mn, X86_LAPIC_BASE); mn += 4u;
    wr32 (buf + mn, 1u); mn += 4u; /* PCAT_COMPAT = dual 8259 present */
    uint32 ncpus = x86_sys.ncpus ? x86_sys.ncpus : 1u;
    for (uint32 c = 0; c < ncpus; c++) {
        buf[mn++] = 0u; /* Type 0: Processor Local APIC */
        buf[mn++] = 8u;
        buf[mn++] = (uint8)c; /* ACPI Processor ID */
        buf[mn++] = (uint8)c; /* APIC ID */
        wr32 (buf + mn, 1u); mn += 4u; /* Enabled */
    }
    /* Type 1: I/O APIC (12 bytes) */
    buf[mn++] = 1u;
    buf[mn++] = 12u;
    buf[mn++] = ncpus ? (uint8)ncpus : 1u; /* I/O APIC ID */
    buf[mn++] = 0u;
    wr32 (buf + mn, X86_IOAPIC_BASE); mn += 4u;
    wr32 (buf + mn, 0u); mn += 4u; /* GSI Base */
    /* Type 2: Interrupt Source Override — IRQ 0 -> GSI 2 */
    buf[mn++] = 2u; buf[mn++] = 10u; buf[mn++] = 0u; buf[mn++] = 0u;
    wr32 (buf + mn, 2u); mn += 4u; wr16 (buf + mn, 0u); mn += 2u;
    /* Type 2: Interrupt Source Override — IRQ 9 (SCI) level-active-low */
    buf[mn++] = 2u; buf[mn++] = 10u; buf[mn++] = 0u; buf[mn++] = 9u;
    wr32 (buf + mn, 9u); mn += 4u; wr16 (buf + mn, 0x000Du); mn += 2u;
    acpi_fill_hdr (buf, "APIC", mn, 1u, "K8MADT  ");
    acpi_set_cksum (buf, mn, 9u);
    acpi_write_guest (madt_addr, buf, mn);
    cur = (cur + mn + 15u) & ~15u;

    /* 4. SRAT (NUMA node 0 CPU + Memory affinity, incl. >4 GB if present) */
    uint32 srat_addr = cur;
    memset (buf, 0, sizeof (buf));
    uint32 sn = 36u;
    wr32 (buf + sn, 1u); sn += 4u; /* Table Revision (reserved = 1) */
    wr64 (buf + sn, 0ULL); sn += 8u;
    for (uint32 c = 0; c < ncpus; c++) {
        buf[sn++] = 0u; /* Processor Local APIC Affinity */
        buf[sn++] = 16u;
        buf[sn++] = 0u;        /* Proximity Domain [7:0] = 0 */
        buf[sn++] = (uint8)c;  /* APIC ID */
        wr32 (buf + sn, 1u); sn += 4u; /* Enabled */
        buf[sn++] = 0u;        /* Local SAPIC EID */
        memset (buf + sn, 0, 3); sn += 3u;
        wr32 (buf + sn, 0u); sn += 4u; /* Clock Domain */
    }
    /* Memory Affinity: low RAM (0 .. low_ram) */
    buf[sn++] = 1u; buf[sn++] = 40u;
    wr32 (buf + sn, 0u); sn += 4u;              /* Proximity Domain = 0 */
    wr16 (buf + sn, 0u); sn += 2u;
    wr64 (buf + sn, 0ULL); sn += 8u;            /* Base = 0 */
    wr64 (buf + sn, (t_uint64)low_ram); sn += 8u;
    wr32 (buf + sn, 0u); sn += 4u;
    wr32 (buf + sn, 1u); sn += 4u;              /* Flags: Enabled */
    wr64 (buf + sn, 0ULL); sn += 8u;
    /* Memory Affinity: high RAM (>4 GB) if mem_size64 > X86_K8_PCI_HOLE_BASE */
    if (x86_sys.mem_size64 > X86_K8_PCI_HOLE_BASE) {
        t_uint64 hi_len = x86_sys.mem_size64 - X86_K8_PCI_HOLE_BASE;
        buf[sn++] = 1u; buf[sn++] = 40u;
        wr32 (buf + sn, 0u); sn += 4u;
        wr16 (buf + sn, 0u); sn += 2u;
        wr64 (buf + sn, X86_K8_HIGH_RAM_BASE); sn += 8u;
        wr64 (buf + sn, hi_len); sn += 8u;
        wr32 (buf + sn, 0u); sn += 4u;
        wr32 (buf + sn, 1u); sn += 4u;
        wr64 (buf + sn, 0ULL); sn += 8u;
    }
    acpi_fill_hdr (buf, "SRAT", sn, 1u, "K8SRAT  ");
    acpi_set_cksum (buf, sn, 9u);
    acpi_write_guest (srat_addr, buf, sn);
    cur = (cur + sn + 15u) & ~15u;

    /* 5. RSDT (32-bit pointers) */
    uint32 rsdt_addr = cur;
    uint32 rsdt_len = 36u + 3u * 4u;
    memset (buf, 0, rsdt_len);
    acpi_fill_hdr (buf, "RSDT", rsdt_len, 1u, "K8RSDT  ");
    wr32 (buf + 36, fadt_addr);
    wr32 (buf + 40, madt_addr);
    wr32 (buf + 44, srat_addr);
    acpi_set_cksum (buf, rsdt_len, 9u);
    acpi_write_guest (rsdt_addr, buf, rsdt_len);
    cur = (cur + rsdt_len + 15u) & ~15u;

    /* 6. XSDT (64-bit pointers) [ACPI20] §5.2.7 */
    uint32 xsdt_addr = cur;
    uint32 xsdt_len = 36u + 3u * 8u;
    memset (buf, 0, xsdt_len);
    acpi_fill_hdr (buf, "XSDT", xsdt_len, 1u, "K8XSDT  ");
    wr64 (buf + 36, (t_uint64)fadt_addr);
    wr64 (buf + 44, (t_uint64)madt_addr);
    wr64 (buf + 52, (t_uint64)srat_addr);
    acpi_set_cksum (buf, xsdt_len, 9u);
    acpi_write_guest (xsdt_addr, buf, xsdt_len);

    /* 7. RSDP v2 at 0x000E0000 [ACPI20] §5.2.5.3 */
    memset (buf, 0, 36);
    memcpy (buf + 0, "RSD PTR ", 8);
    /* buf[8] = v1 checksum (bytes 0..19) */
    memcpy (buf + 9, "SIMHNG", 6);
    buf[15] = 2u;                               /* Revision = 2 (ACPI 2.0+) */
    wr32 (buf + 16, rsdt_addr);                 /* RsdtAddress */
    wr32 (buf + 20, 36u);                       /* Length */
    wr64 (buf + 24, (t_uint64)xsdt_addr);       /* XsdtAddress */
    acpi_set_cksum (buf, 20u, 8u);
    acpi_set_cksum (buf, 36u, 32u);
    acpi_write_guest (X86_ACPI_RSDP_ADDR, buf, 36u);
}

static uint32 acpi_read_pm_tmr (void)
{
    t_uint64 dt_ns = x86_monotonic_ns () - acpi.tmr_base_ns;
    /* 3.579545 MHz => ticks = dt_ns * 3579545 / 1e9 */
    t_uint64 ticks = (dt_ns * 3579545ULL) / 1000000000ULL;
    return (uint32)(ticks & 0x00FFFFFFULL); /* 24-bit ACPI PM Timer */
}

t_bool x86_acpi_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (x86_sys.machine != X86_MACH_K8)
        return FALSE;
    if (port < X86_ACPI_PM_BASE || port > X86_ACPI_PM_END)
        return FALSE;
    uint32 off = (uint32)(port - X86_ACPI_PM_BASE);
    uint32 res = 0;
    if (off == 0x00u)
        res = acpi.pm1a_sts;
    else if (off == 0x02u)
        res = acpi.pm1a_en;
    else if (off == 0x04u)
        res = acpi.pm1a_cnt;
    else if (off >= 0x08u && off < 0x0Cu) {
        uint32 t = acpi_read_pm_tmr ();
        res = t >> ((off - 0x08u) * 8u);
    } else if (off == 0x20u)
        res = acpi.gpe0_sts;
    else if (off == 0x24u)
        res = acpi.gpe0_en;
    if (size == 1u)
        res &= 0xFFu;
    else if (size == 2u)
        res &= 0xFFFFu;
    *val = res;
    return TRUE;
}

t_bool x86_acpi_io_wr (uint16 port, uint32 val, uint32 size)
{
    (void)size;
    if (x86_sys.machine != X86_MACH_K8)
        return FALSE;
    if (port < X86_ACPI_PM_BASE || port > X86_ACPI_PM_END)
        return FALSE;
    uint32 off = (uint32)(port - X86_ACPI_PM_BASE);
    if (off == 0x00u)
        acpi.pm1a_sts &= (uint16)~val; /* RW1C */
    else if (off == 0x02u)
        acpi.pm1a_en = (uint16)val;
    else if (off == 0x04u) {
        acpi.pm1a_cnt = (uint16)(val & ~X86_ACPI_PM1_SLP_EN);
        if (val & X86_ACPI_PM1_SLP_EN) {
            uint32 typ = (val & X86_ACPI_PM1_SLP_TYP_MK) >> X86_ACPI_PM1_SLP_TYP_SH;
            if (typ == X86_ACPI_SLP_TYP_S5)
                acpi.poweroff_req = TRUE;
        }
    } else if (off == 0x20u)
        acpi.gpe0_sts &= ~val; /* RW1C */
    else if (off == 0x24u)
        acpi.gpe0_en = val;
    return TRUE;
}

t_bool x86_acpi_poweroff_requested (void)
{
    return acpi.poweroff_req;
}

void x86_acpi_clear_poweroff (void)
{
    acpi.poweroff_req = FALSE;
}

t_uint64 x86_acpi_get_table_base (void)
{
    return acpi.table_base;
}
