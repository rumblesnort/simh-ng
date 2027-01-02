/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_acpi.h: Clean-room ACPI 2.0c static table generator & AMD-8111 PM I/O
 * for the AMD Opteron K8 (SET MACHINE K8) board target.
 *
 * Architecture references:
 *   - [ACPI20]      ACPI Specification, Revision 2.0c (§5.2, §6.2, §19)
 *   - [AMD-8111]    AMD-8111 HyperTransport I/O Hub Data Sheet (24674)
 *   - [AMD-K8-BKDG] BIOS and Kernel Developer's Guide for AMD Opteron (26094)
 */

#ifndef X86_ACPI_H_
#define X86_ACPI_H_

#include "x86_defs.h"

/* AMD-8111 ACPI PM I/O register block (matches FADT PM1a/PM_TMR/GPE0) */
#define X86_ACPI_PM_BASE        0xB000u
#define X86_ACPI_PM1A_STS       (X86_ACPI_PM_BASE + 0x00u) /* 16-bit RW1C */
#define X86_ACPI_PM1A_EN        (X86_ACPI_PM_BASE + 0x02u) /* 16-bit RW   */
#define X86_ACPI_PM1A_CNT       (X86_ACPI_PM_BASE + 0x04u) /* 16-bit RW   */
#define X86_ACPI_PM_TMR         (X86_ACPI_PM_BASE + 0x08u) /* 32-bit RO   */
#define X86_ACPI_GPE0_STS       (X86_ACPI_PM_BASE + 0x20u) /* 32-bit RW1C */
#define X86_ACPI_GPE0_EN        (X86_ACPI_PM_BASE + 0x24u) /* 32-bit RW   */
#define X86_ACPI_PM_END         (X86_ACPI_PM_BASE + 0x3Fu)

/* PM1_CNT bits [ACPI20] §4.7.3.2 */
#define X86_ACPI_PM1_SCI_EN     (1u << 0)
#define X86_ACPI_PM1_SLP_TYP_SH 10u
#define X86_ACPI_PM1_SLP_TYP_MK (7u << X86_ACPI_PM1_SLP_TYP_SH)
#define X86_ACPI_PM1_SLP_EN     (1u << 13)
#define X86_ACPI_SLP_TYP_S5     5u

/* Guest physical address of ACPI 2.0 RSDP (in classic 0xE0000..0xFFFFF scan window) */
#define X86_ACPI_RSDP_ADDR      0x000E0000u
/* Reserved ACPI reclaimable table area (64 KB below 4 GB PCI hole or RAM top) */
#define X86_ACPI_TABLE_SIZE     0x00010000u

/* PCI hole start for >4 GB K8 systems (3.5 GB) */
#define X86_K8_PCI_HOLE_BASE    0xE0000000ULL
#define X86_K8_HIGH_RAM_BASE    0x100000000ULL

extern void   x86_acpi_reset (void);
extern void   x86_acpi_build_tables (void);
extern t_bool x86_acpi_io_rd (uint16 port, uint32 size, uint32 *val);
extern t_bool x86_acpi_io_wr (uint16 port, uint32 val, uint32 size);
extern t_bool x86_acpi_poweroff_requested (void);
extern void   x86_acpi_clear_poweroff (void);
extern t_uint64 x86_acpi_get_table_base (void);

#endif /* X86_ACPI_H_ */
