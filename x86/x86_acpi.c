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
 *   - FACS (64-byte aligned firmware ACPI control structure)
 *   - FACP / FADT rev 3 (PM1a_EVT/CNT, PM_TMR, GPE0, SCI IRQ 9, SCI_EN=1)
 *   - APIC / MADT (Local APICs, I/O APIC, ISOs, Local APIC NMI)
 *   - SRAT (NUMA CPU & memory affinity, including >4 GB segment)
 *   - DSDT (two-pass AML emitter: \_S5, \_PIC, \_SB.PCI0 + _CRS + _PRT + LPC devs)
 *
 * Architecture references:
 *   - [ACPI20]      ACPI Specification, Revision 2.0c (§5.2, §6.2, §6.4, §19)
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
    memcpy (h + 10, "SIMHNG", 6);
    memcpy (h + 16, oem_tbl, 8);
    wr32 (h + 24, 1u);
    memcpy (h + 28, "SMHG", 4);
    wr32 (h + 32, 1u);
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

/* =========================================================================
 * Minimal robust AML PkgLength builder (P1-29) [ACPI20] §19.2.4
 * Reserves 2 bytes initially; shifts or compacts cleanly on close.
 * ========================================================================= */
typedef struct aml_buf {
    uint8 *data;
    uint32 pos;
    uint32 cap;
} AML_BUF;

static void aml_b (AML_BUF *b, uint8 v)
{
    if (b->pos < b->cap) b->data[b->pos++] = v;
}

static void aml_bytes (AML_BUF *b, const void *src, uint32 n)
{
    if (b->pos + n <= b->cap) {
        memcpy (b->data + b->pos, src, n);
        b->pos += n;
    }
}

static void aml_w16 (AML_BUF *b, uint16 v)
{
    uint8 t[2]; wr16 (t, v); aml_bytes (b, t, 2);
}

static void aml_w32 (AML_BUF *b, uint32 v)
{
    uint8 t[4]; wr32 (t, v); aml_bytes (b, t, 4);
}

static void aml_name_seg (AML_BUF *b, const char s[4])
{
    aml_bytes (b, s, 4);
}

/* Reserve 4 bytes for PkgLength; aml_end_pkg patches exact 1/2/3-byte encoding */
static uint32 aml_begin_pkg (AML_BUF *b)
{
    uint32 off = b->pos;
    aml_b (b, 0); aml_b (b, 0); aml_b (b, 0); aml_b (b, 0);
    return off;
}

static void aml_end_pkg (AML_BUF *b, uint32 start_off)
{
    uint32 body_len = b->pos - (start_off + 4u);
    uint8 enc[3];
    uint32 enc_len = 0;
    if (body_len + 1u < 64u) {
        enc[0] = (uint8)(body_len + 1u);
        enc_len = 1u;
    } else if (body_len + 2u < 4096u) {
        uint32 tot = body_len + 2u;
        enc[0] = (uint8)(0x40u | (tot & 0x0Fu));
        enc[1] = (uint8)((tot >> 4) & 0xFFu);
        enc_len = 2u;
    } else {
        uint32 tot = body_len + 3u;
        enc[0] = (uint8)(0x80u | (tot & 0x0Fu));
        enc[1] = (uint8)((tot >> 4) & 0xFFu);
        enc[2] = (uint8)((tot >> 12) & 0xFFu);
        enc_len = 3u;
    }
    memmove (b->data + start_off + enc_len, b->data + start_off + 4u, body_len);
    memcpy (b->data + start_off, enc, enc_len);
    b->pos = start_off + enc_len + body_len;
}

static void aml_name_eisa (AML_BUF *b, uint32 eisa_id)
{
    aml_b (b, 0x08); aml_name_seg (b, "_HID");
    aml_b (b, 0x0C); aml_w32 (b, eisa_id);
}

static void aml_io_res (AML_BUF *res, uint16 base, uint16 len)
{
    aml_b (res, 0x47); /* IO Resource Descriptor */
    aml_b (res, 0x01); /* 16-bit decode */
    aml_w16 (res, base);
    aml_w16 (res, base);
    aml_b (res, 0x01); /* alignment */
    aml_b (res, (uint8)(len & 0xFFu));
}

static void aml_emit_simple_dev (AML_BUF *b, const char name[4], uint32 eisa_id,
                                 uint16 io_base, uint16 io_len, uint8 irq)
{
    aml_b (b, 0x5B); aml_b (b, 0x82); /* DeviceOp */
    uint32 p = aml_begin_pkg (b);
    aml_name_seg (b, name);
    aml_name_eisa (b, eisa_id);
    if (io_len > 0u) {
        uint8 rbuf[32];
        AML_BUF rb = { rbuf, 0, sizeof (rb) };
        aml_io_res (&rb, io_base, io_len);
        if (irq > 0u) {
            aml_b (&rb, 0x22); /* IRQNoFlags */
            aml_w16 (&rb, (uint16)(1u << irq));
        }
        aml_b (&rb, 0x79); aml_b (&rb, 0x00); /* EndTag */
        aml_b (b, 0x08); aml_name_seg (b, "_CRS");
        aml_b (b, 0x11); /* BufferOp */
        uint32 bp = aml_begin_pkg (b);
        aml_b (b, 0x0A); aml_b (b, (uint8)rb.pos);
        aml_bytes (b, rbuf, rb.pos);
        aml_end_pkg (b, bp);
    }
    aml_end_pkg (b, p);
}

/*
 * Clean-room AML DSDT [ACPI20] §19:
 *   Name(\_S5_, Package(4) { 5, 5, 0, 0 })
 *   Method(\_PIC, 1, NotSerialized) { }
 *   Scope(\_SB_) {
 *     Device(PCI0) { _HID, _ADR, _UID, _BBN, _CRS, _PRT, LPC child devices }
 *   }
 */
static uint32 acpi_emit_dsdt (uint8 *buf, uint32 cap)
{
    AML_BUF b = { buf + 36u, 0u, cap - 36u };

    /* Name(\_S5_, Package(4) { 5, 5, 0, 0 }) */
    aml_b (&b, 0x08); aml_name_seg (&b, "_S5_");
    aml_b (&b, 0x12);
    {
        uint32 p = aml_begin_pkg (&b);
        aml_b (&b, 0x04);
        aml_b (&b, 0x0A); aml_b (&b, X86_ACPI_SLP_TYP_S5);
        aml_b (&b, 0x0A); aml_b (&b, X86_ACPI_SLP_TYP_S5);
        aml_b (&b, 0x0A); aml_b (&b, 0x00);
        aml_b (&b, 0x0A); aml_b (&b, 0x00);
        aml_end_pkg (&b, p);
    }

    /* Method(\_PIC, 1, NotSerialized) { } */
    aml_b (&b, 0x14);
    {
        uint32 p = aml_begin_pkg (&b);
        aml_name_seg (&b, "_PIC");
        aml_b (&b, 0x01); /* 1 arg, NotSerialized */
        aml_end_pkg (&b, p);
    }

    /* Scope(\_SB_) */
    aml_b (&b, 0x10);
    uint32 sb_pkg = aml_begin_pkg (&b);
    aml_name_seg (&b, "_SB_");

    /* Device(PCI0) */
    aml_b (&b, 0x5B); aml_b (&b, 0x82);
    uint32 pci_pkg = aml_begin_pkg (&b);
    aml_name_seg (&b, "PCI0");
    aml_name_eisa (&b, 0x030AD041u); /* PNP0A03 */
    aml_b (&b, 0x08); aml_name_seg (&b, "_ADR"); aml_b (&b, 0x00);
    aml_b (&b, 0x08); aml_name_seg (&b, "_UID"); aml_b (&b, 0x00);
    aml_b (&b, 0x08); aml_name_seg (&b, "_BBN"); aml_b (&b, 0x00);

    /* PCI0._CRS: bus 0..255, IO 0..0CF7, 0CF8..0CFF, 0D00..FFFF, MMIO E0000000..FEBFFFFF */
    {
        uint8 crs[96];
        AML_BUF cb = { crs, 0, sizeof (crs) };
        /* WordBusNumber (0..255) */
        aml_b (&cb, 0x88); aml_w16 (&cb, 13u);
        aml_b (&cb, 0x02); aml_b (&cb, 0x00); aml_b (&cb, 0x00);
        aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x00FFu);
        aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x0100u);
        /* IO 0x0CF8..0x0CFF */
        aml_io_res (&cb, 0x0CF8u, 0x08u);
        /* WordIO 0x0000..0x0CF7 */
        aml_b (&cb, 0x88); aml_w16 (&cb, 13u);
        aml_b (&cb, 0x01); aml_b (&cb, 0x00); aml_b (&cb, 0x03);
        aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x0CF7u);
        aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x0CF8u);
        /* WordIO 0x0D00..0xFFFF */
        aml_b (&cb, 0x88); aml_w16 (&cb, 13u);
        aml_b (&cb, 0x01); aml_b (&cb, 0x00); aml_b (&cb, 0x03);
        aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0x0D00u); aml_w16 (&cb, 0xFFFFu);
        aml_w16 (&cb, 0x0000u); aml_w16 (&cb, 0xF300u);
        /* DWordMemory 0xE0000000..0xFEBFFFFF */
        aml_b (&cb, 0x87); aml_w16 (&cb, 23u);
        aml_b (&cb, 0x00); aml_b (&cb, 0x00); aml_b (&cb, 0x01);
        aml_w32 (&cb, 0x00000000u);
        aml_w32 (&cb, 0xE0000000u);
        aml_w32 (&cb, 0xFEBFFFFFu);
        aml_w32 (&cb, 0x00000000u);
        aml_w32 (&cb, 0x1EC00000u);
        aml_b (&cb, 0x79); aml_b (&cb, 0x00); /* EndTag */

        aml_b (&b, 0x08); aml_name_seg (&b, "_CRS");
        aml_b (&b, 0x11); /* BufferOp */
        uint32 cp = aml_begin_pkg (&b);
        aml_b (&b, 0x0A); aml_b (&b, (uint8)cb.pos);
        aml_bytes (&b, crs, cb.pos);
        aml_end_pkg (&b, cp);
    }

    /* Dynamic _PRT for RTL8139 (0:3), MSER, SYM */
    {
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
        aml_b (&b, 0x08); aml_name_seg (&b, "_PRT");
        aml_b (&b, 0x12);
        uint32 pp = aml_begin_pkg (&b);
        aml_b (&b, (uint8)rc);
        for (uint32 i = 0; i < rc; i++) {
            aml_b (&b, 0x12);
            uint32 ep = aml_begin_pkg (&b);
            aml_b (&b, 0x04);
            aml_b (&b, 0x0C); aml_w32 (&b, (routes[i].dev << 16) | 0xFFFFu);
            aml_b (&b, 0x0A); aml_b (&b, (uint8)routes[i].pin);
            aml_b (&b, 0x00); /* Zero = global GSI */
            aml_b (&b, 0x0A); aml_b (&b, (uint8)routes[i].irq);
            aml_end_pkg (&b, ep);
        }
        aml_end_pkg (&b, pp);
    }

    /* Standard LPC/ISA child devices (P1-28) */
    aml_emit_simple_dev (&b, "PS2K", 0x0303D041u, 0x0060u, 0x05u, 1u);  /* PNP0303 keyboard */
    aml_emit_simple_dev (&b, "PS2M", 0x130FD041u, 0x0000u, 0x00u, 12u); /* PNP0F13 PS/2 mouse */
    aml_emit_simple_dev (&b, "COM1", 0x0105D041u, 0x03F8u, 0x08u, 4u);  /* PNP0501 serial */
    aml_emit_simple_dev (&b, "RTC0", 0x000BD041u, 0x0070u, 0x02u, 8u);  /* PNP0B00 RTC */
    aml_emit_simple_dev (&b, "TMR0", 0x0001D041u, 0x0040u, 0x04u, 0u);  /* PNP0100 PIT */
    aml_emit_simple_dev (&b, "PIC0", 0x0000D041u, 0x0020u, 0x02u, 0u);  /* PNP0000 PIC */
    aml_emit_simple_dev (&b, "MBRD", 0x020CD041u, X86_ACPI_PM_BASE, 0x40u, 0u); /* PNP0C02 ACPI PM */

    aml_end_pkg (&b, pci_pkg);
    aml_end_pkg (&b, sb_pkg);

    uint32 total = 36u + b.pos;
    acpi_fill_hdr (buf, "DSDT", total, 2u, "K8DSDT  ");
    acpi_set_cksum (buf, total, 9u);
    return total;
}

void x86_acpi_reset (void)
{
    memset (&acpi, 0, sizeof (acpi));
    /* [ACPI20] §4.7.2.2 / P0-10: SMI_CMD == 0 -> hardware-ACPI-only, SCI_EN=1 on reset */
    acpi.pm1a_cnt = X86_ACPI_PM1_SCI_EN;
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

    uint8 buf[1024];
    uint32 cur = base;

    /* 0. FACS (64-byte aligned, 64 bytes) [ACPI20] §5.2.9 (P1-27) */
    uint32 facs_addr = (cur + 63u) & ~63u;
    memset (buf, 0, 64u);
    memcpy (buf + 0, "FACS", 4);
    wr32 (buf + 4, 64u);
    acpi_write_guest (facs_addr, buf, 64u);
    cur = facs_addr + 64u;

    /* 1. DSDT */
    uint32 dsdt_addr = cur;
    memset (buf, 0, sizeof (buf));
    uint32 dsdt_len = acpi_emit_dsdt (buf, sizeof (buf));
    acpi_write_guest (dsdt_addr, buf, dsdt_len);
    cur = (cur + dsdt_len + 15u) & ~15u;

    /* 2. FADT / FACP (ACPI 2.0c rev 3, 244 bytes) [ACPI20] §5.2.8 */
    uint32 fadt_addr = cur;
    uint32 fadt_len = 244u;
    memset (buf, 0, fadt_len);
    acpi_fill_hdr (buf, "FACP", fadt_len, 3u, "K8FADT  ");
    wr32 (buf + 36, facs_addr);                     /* FIRMWARE_CTRL (32-bit) */
    wr32 (buf + 40, dsdt_addr);                     /* DSDT (32-bit) */
    buf[45] = 0;                                    /* Preferred_PM_Profile */
    wr16 (buf + 46, 9u);                            /* SCI_INT = IRQ 9 */
    wr32 (buf + 48, 0u);                            /* SMI_CMD = 0 (hardware-ACPI-only) */
    wr32 (buf + 56, X86_ACPI_PM1A_STS);             /* PM1a_EVT_BLK */
    wr32 (buf + 64, X86_ACPI_PM1A_CNT);             /* PM1a_CNT_BLK */
    wr32 (buf + 76, X86_ACPI_PM_TMR);               /* PM_TMR_BLK */
    wr32 (buf + 80, X86_ACPI_GPE0_STS);             /* GPE0_BLK */
    buf[88] = 4u;                                   /* PM1_EVT_LEN */
    buf[89] = 2u;                                   /* PM1_CNT_LEN */
    buf[91] = 4u;                                   /* PM_TMR_LEN */
    buf[92] = 8u;                                   /* GPE0_BLK_LEN */
    wr16 (buf + 96, 101u);                          /* P_LVL2_LAT (disabled) */
    wr16 (buf + 98, 101u);                          /* P_LVL3_LAT (disabled) */
    wr16 (buf + 109, 0x0003u);                      /* IAPC_BOOT_ARCH: LEGACY_DEVICES | 8042 */
    /* P1-26: WBINVD (bit0) | PROC_C1 (bit2) | SLP_BUTTON (bit5); fixed PWRBTN (bit4=0) */
    wr32 (buf + 112, (1u << 0) | (1u << 2) | (1u << 5));
    wr64 (buf + 132, (t_uint64)facs_addr);          /* X_FIRMWARE_CTRL */
    wr64 (buf + 140, (t_uint64)dsdt_addr);          /* X_DSDT */
    acpi_fill_gas (buf + 148, 1u, 32u, 0u, 2u, X86_ACPI_PM1A_STS);
    acpi_fill_gas (buf + 172, 1u, 16u, 0u, 2u, X86_ACPI_PM1A_CNT);
    acpi_fill_gas (buf + 208, 1u, 32u, 0u, 3u, X86_ACPI_PM_TMR);
    acpi_fill_gas (buf + 220, 1u, 64u, 0u, 1u, X86_ACPI_GPE0_STS);
    acpi_set_cksum (buf, fadt_len, 9u);
    acpi_write_guest (fadt_addr, buf, fadt_len);
    cur = (cur + fadt_len + 15u) & ~15u;

    /* 3. MADT / APIC [ACPI20] §5.2.11 */
    uint32 madt_addr = cur;
    memset (buf, 0, sizeof (buf));
    uint32 mn = 36u;
    wr32 (buf + mn, X86_LAPIC_BASE); mn += 4u;
    wr32 (buf + mn, 1u); mn += 4u; /* PCAT_COMPAT */
    uint32 ncpus = x86_sys.ncpus ? x86_sys.ncpus : 1u;
    for (uint32 c = 0; c < ncpus; c++) {
        buf[mn++] = 0u; /* Type 0: Processor Local APIC */
        buf[mn++] = 8u;
        buf[mn++] = (uint8)c;
        buf[mn++] = (uint8)c;
        wr32 (buf + mn, 1u); mn += 4u;
    }
    /* Type 1: I/O APIC (12 bytes) */
    buf[mn++] = 1u;
    buf[mn++] = 12u;
    buf[mn++] = ncpus ? (uint8)ncpus : 1u;
    buf[mn++] = 0u;
    wr32 (buf + mn, X86_IOAPIC_BASE); mn += 4u;
    wr32 (buf + mn, 0u); mn += 4u;
    /* Type 2: ISO — IRQ 0 -> GSI 2 */
    buf[mn++] = 2u; buf[mn++] = 10u; buf[mn++] = 0u; buf[mn++] = 0u;
    wr32 (buf + mn, 2u); mn += 4u; wr16 (buf + mn, 0u); mn += 2u;
    /* Type 2: ISO — IRQ 9 (SCI) active-low level-triggered = 0x000F (P1-25) */
    buf[mn++] = 2u; buf[mn++] = 10u; buf[mn++] = 0u; buf[mn++] = 9u;
    wr32 (buf + mn, 9u); mn += 4u; wr16 (buf + mn, 0x000Fu); mn += 2u;
    /* Type 4: Local APIC NMI (all CPUs, LINT1, P1-33) */
    buf[mn++] = 4u; buf[mn++] = 6u; buf[mn++] = 0xFFu;
    wr16 (buf + mn, 0x0005u); mn += 2u; buf[mn++] = 1u;
    acpi_fill_hdr (buf, "APIC", mn, 1u, "K8MADT  ");
    acpi_set_cksum (buf, mn, 9u);
    acpi_write_guest (madt_addr, buf, mn);
    cur = (cur + mn + 15u) & ~15u;

    /* 4. SRAT (NUMA node 0 CPU + Memory affinity, incl. >4 GB if present) */
    uint32 srat_addr = cur;
    memset (buf, 0, sizeof (buf));
    uint32 sn = 36u;
    wr32 (buf + sn, 1u); sn += 4u;
    wr64 (buf + sn, 0ULL); sn += 8u;
    for (uint32 c = 0; c < ncpus; c++) {
        buf[sn++] = 0u;
        buf[sn++] = 16u;
        buf[sn++] = 0u;
        buf[sn++] = (uint8)c;
        wr32 (buf + sn, 1u); sn += 4u;
        buf[sn++] = 0u;
        memset (buf + sn, 0, 3); sn += 3u;
        wr32 (buf + sn, 0u); sn += 4u;
    }
    buf[sn++] = 1u; buf[sn++] = 40u;
    wr32 (buf + sn, 0u); sn += 4u;
    wr16 (buf + sn, 0u); sn += 2u;
    wr64 (buf + sn, 0ULL); sn += 8u;
    wr64 (buf + sn, (t_uint64)low_ram); sn += 8u;
    wr32 (buf + sn, 0u); sn += 4u;
    wr32 (buf + sn, 1u); sn += 4u;
    wr64 (buf + sn, 0ULL); sn += 8u;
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
    memcpy (buf + 9, "SIMHNG", 6);
    buf[15] = 2u;
    wr32 (buf + 16, rsdt_addr);
    wr32 (buf + 20, 36u);
    wr64 (buf + 24, (t_uint64)xsdt_addr);
    acpi_set_cksum (buf, 20u, 8u);
    acpi_set_cksum (buf, 36u, 32u);
    acpi_write_guest (X86_ACPI_RSDP_ADDR, buf, 36u);
}

static uint32 acpi_read_pm_tmr (void)
{
    t_uint64 dt_ns = x86_monotonic_ns () - acpi.tmr_base_ns;
    t_uint64 ticks = (dt_ns * 3579545ULL) / 1000000000ULL;
    return (uint32)(ticks & 0x00FFFFFFULL);
}

t_bool x86_acpi_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (x86_sys.machine != X86_MACH_K8)
        return FALSE;
    if (port < X86_ACPI_PM_BASE || port > X86_ACPI_PM_END)
        return FALSE;
    uint32 off = (uint32)(port - X86_ACPI_PM_BASE);
    uint32 res = 0;
    /* Byte/word/dword lane-aware access (P1-30) */
    if (off < 0x02u) {
        res = (uint32)acpi.pm1a_sts >> ((off & 1u) * 8u);
    } else if (off < 0x04u) {
        res = (uint32)acpi.pm1a_en >> ((off & 1u) * 8u);
    } else if (off < 0x06u) {
        res = (uint32)acpi.pm1a_cnt >> ((off & 1u) * 8u);
    } else if (off >= 0x08u && off < 0x0Cu) {
        res = acpi_read_pm_tmr () >> ((off - 0x08u) * 8u);
    } else if (off >= 0x20u && off < 0x24u) {
        res = acpi.gpe0_sts >> ((off & 3u) * 8u);
    } else if (off >= 0x24u && off < 0x28u) {
        res = acpi.gpe0_en >> ((off & 3u) * 8u);
    }
    if (size == 1u) res &= 0xFFu;
    else if (size == 2u) res &= 0xFFFFu;
    *val = res;
    return TRUE;
}

t_bool x86_acpi_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (x86_sys.machine != X86_MACH_K8)
        return FALSE;
    if (port < X86_ACPI_PM_BASE || port > X86_ACPI_PM_END)
        return FALSE;
    uint32 off = (uint32)(port - X86_ACPI_PM_BASE);
    uint32 mask = (size == 1u) ? 0xFFu : (size == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    uint32 v = val & mask;
    if (off < 0x02u) {
        acpi.pm1a_sts &= (uint16)~(v << ((off & 1u) * 8u)); /* RW1C byte lane */
    } else if (off < 0x04u) {
        uint32 sh = (off & 1u) * 8u;
        acpi.pm1a_en = (uint16)((acpi.pm1a_en & ~(mask << sh)) | (v << sh));
    } else if (off < 0x06u) {
        uint32 sh = (off & 1u) * 8u;
        uint32 full = (acpi.pm1a_cnt & ~(mask << sh)) | (v << sh);
        /* P0-10: keep SCI_EN sticky-1 while SMI_CMD == 0 */
        acpi.pm1a_cnt = (uint16)((full & ~X86_ACPI_PM1_SLP_EN) | X86_ACPI_PM1_SCI_EN);
        if (full & X86_ACPI_PM1_SLP_EN) {
            uint32 typ = (full & X86_ACPI_PM1_SLP_TYP_MK) >> X86_ACPI_PM1_SLP_TYP_SH;
            if (typ == X86_ACPI_SLP_TYP_S5)
                acpi.poweroff_req = TRUE;
        }
    } else if (off >= 0x20u && off < 0x24u) {
        acpi.gpe0_sts &= ~(v << ((off & 3u) * 8u)); /* RW1C byte lane */
    } else if (off >= 0x24u && off < 0x28u) {
        uint32 sh = (off & 3u) * 8u;
        acpi.gpe0_en = (acpi.gpe0_en & ~(mask << sh)) | (v << sh);
    }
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
