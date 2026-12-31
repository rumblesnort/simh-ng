/* mips_banner.c: Dynamic Clean-Room Firmware Boot Banner Generator [FB-021]
 *
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Clean-Room Sources Cited:
 *   [FB-021] simh-ng Dynamic Clean-Room Firmware Boot Banners & Hardware Probe
 *            Specification (FIRMWARE_BOOT_BANNER_SPEC.md §§1.3-1.11 & §2).
 *
 * Every emitted line is derived strictly from live SIMH device/unit state at
 * snapshot time (CPU count, RAM size & range, bus slots, framebuffer state,
 * optional expansion cards such as MSER, attached storage units & computed
 * capacities, and live NIC MAC address).
 */

#include "mips_banner.h"
#include "mips_machines.h"
#include "mips_rzdev.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

extern DEVICE cpu_dev;
extern UNIT cpu_unit;
extern uint32 mips_ncpus;

#define BANNER_BUF_MAX 4096u

static char   banner_buf[BANNER_BUF_MAX];
static size_t banner_len = 0;
static size_t banner_pos = 0;

/* Weak optional hooks implemented by board-specific drivers */
#if defined(__GNUC__) || defined(__clang__)
#define BN_WEAK __attribute__((weak))
#else
#define BN_WEAK
#endif

extern const uint8 *mips_lance_get_mac(void) BN_WEAK;
extern const uint8 *mips_tc_lance_get_mac(void) BN_WEAK;
extern const uint8 *ip22_sq_get_mac(void) BN_WEAK;
extern const uint8 *kn5800_xna_get_mac(void) BN_WEAK;
extern void         magnum_sonic_get_mac(uint8 out[6]) BN_WEAK;
extern const uint8 *news_sonic_get_mac(void) BN_WEAK;
extern uint32       mips_tc_fb_get_type(void) BN_WEAK;
extern t_bool       kn01_fb_is_color(void) BN_WEAK;
extern t_bool       ip22_ng1_is_24bit(void) BN_WEAK;
extern t_bool       magnum_mser_is_enabled(void) BN_WEAK;
extern uint32       magnum_fb_get_mode(void) BN_WEAK;

/* Match the exact dtype bitfield layout used by MIPS SCSI drivers */
#ifndef UNIT_V_DTYPE
#define BN_UNIT_V_DTYPE (UNIT_V_UF + 0)
#define BN_UNIT_M_DTYPE 0x1Fu
#define BN_GET_DTYPE(x) (((x) >> BN_UNIT_V_DTYPE) & BN_UNIT_M_DTYPE)
#else
#define BN_GET_DTYPE(x) GET_DTYPE(x)
#endif

typedef struct {
    char  *buf;
    size_t sz;
    size_t len;
} BnWriter;

static void bn_printf(BnWriter *w, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (w->len + 1u >= w->sz)
        return;
    va_start(ap, fmt);
    n = vsnprintf(w->buf + w->len, w->sz - w->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t avail = w->sz - 1u - w->len;
        w->len += ((size_t)n < avail) ? (size_t)n : avail;
    }
}

static void bn_fmt_cap(char *out, size_t sz, t_uint64 bytes)
{
    if (bytes >= (t_uint64)1000u * 1024u * 1024u) {
        double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb < 0.1)
            gb = 0.1;
        snprintf(out, sz, "%.1f GB", gb);
    } else if (bytes >= 1024u * 1024u) {
        unsigned long mb = (unsigned long)(bytes / (1024u * 1024u));
        snprintf(out, sz, "%lu MB", mb);
    } else if (bytes >= 1024u) {
        unsigned long kb = (unsigned long)(bytes / 1024u);
        snprintf(out, sz, "%lu KB", kb);
    } else {
        snprintf(out, sz, "%lu B", (unsigned long)bytes);
    }
}

static t_uint64 bn_unit_bytes(const UNIT *uptr)
{
    return (t_uint64)mips_storage_unit_bytes(uptr);
}

static void bn_fmt_mac(char *out, size_t sz, const uint8 *mac, char sep)
{
    if (mac == NULL) {
        snprintf(out, sz, "00%c00%c00%c00%c00%c00", sep, sep, sep, sep, sep);
        return;
    }
    snprintf(out, sz, "%02X%c%02X%c%02X%c%02X%c%02X%c%02X",
             mac[0], sep, mac[1], sep, mac[2], sep,
             mac[3], sep, mac[4], sep, mac[5]);
}

static void bn_box(BnWriter *w, const char *title, const char *console_line)
{
    /* Canonical 6-line compact side-by-side Interlocking S-Diamond ASCII mark
     * (STYLE_GUIDE.md §1.3). Strictly pure 7-bit monochrome ASCII (zero ANSI
     * escapes) for VT100 / guest serial ROM / os_regress.py compatibility. */
    bn_printf(w, "     ______     %.64s\n", title);
    bn_printf(w, "   /###/\\###\\   (C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)\n");
    bn_printf(w, "  |###|\\_ \\##|  Licensed under the BSD 3-Clause License\n");
    bn_printf(w, "  |###\\ _\\/##|  SPDX-License-Identifier: BSD-3-Clause\n");
    bn_printf(w, "   \\###\\/###/   Upstream SIMH components MIT licensed.\n");
    bn_printf(w, "     ------     %.64s\n\n", console_line ? console_line : "Console: Serial (VT100)");
}

static t_bool bn_dev_enabled(const char *name)
{
    DEVICE *dptr = find_dev(name);
    return (dptr != NULL && !(dptr->flags & DEV_DIS));
}

static int bn_scsi_kind(const UNIT *uptr)
{
    const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(uptr);
    uint32 dt;
    if (p != NULL) {
        if (p->devtype == SCSI_CDROM)
            return 1;
        if (p->devtype == SCSI_TAPE)
            return 2;
        return 0;
    }
    dt = BN_GET_DTYPE(uptr->flags);
    if (dt == RRD42_DTYPE || dt == RRD43_DTYPE || dt == RRD44_DTYPE)
        return 1; /* CD-ROM */
    if (dt >= TZ30_DTYPE && dt <= TSZ07_DTYPE)
        return 2; /* tape */
    if (uptr->flags & UNIT_RO)
        return 1;
    return 0; /* disk */
}

static void bn_fmt_model(char *out, size_t sz, const UNIT *uptr, t_bool *out_zblk)
{
    char vendor[16], product[24], rev[8], serial[24];
    t_bool is_zblk = FALSE;
    mips_storage_get_inquiry_info(uptr, vendor, sizeof(vendor),
                                  product, sizeof(product),
                                  rev, sizeof(rev),
                                  serial, sizeof(serial), &is_zblk);
    if (out_zblk)
        *out_zblk = is_zblk;
    if (vendor[0] && product[0])
        snprintf(out, sz, "%s %s", vendor, product);
    else if (product[0])
        snprintf(out, sz, "%s", product);
    else
        snprintf(out, sz, "UNKNOWN");
}

static void bn_probe_rz(BnWriter *w, const char *fmt_disk, const char *fmt_cd, const char *fmt_tape)
{
    DEVICE *dptr = find_dev("RZ");
    uint32 i;
    int found = 0;

    if (dptr == NULL || (dptr->flags & DEV_DIS)) {
        bn_printf(w, "  (none)\n");
        return;
    }

    for (i = 0; i < dptr->numunits; i++) {
        UNIT *uptr = &dptr->units[i];
        char cap[32];
        char model[48];
        char model_tag[56];
        t_bool is_zblk = FALSE;
        int kind;

        if (!(uptr->flags & UNIT_ATT) || (uptr->flags & UNIT_DIS))
            continue;
        if (w->len + 128u >= w->sz) {
            bn_printf(w, "  ... (output truncated)\n");
            return;
        }
        kind = bn_scsi_kind(uptr);
        bn_fmt_cap(cap, sizeof(cap), bn_unit_bytes(uptr));
        bn_fmt_model(model, sizeof(model), uptr, &is_zblk);
        snprintf(model_tag, sizeof(model_tag), "%s%s", model, is_zblk ? " [ZBLK]" : "");
        if (kind == 1) {
            bn_printf(w, fmt_cd, i, model_tag, cap);
        } else if (kind == 2) {
            bn_printf(w, fmt_tape, i, model_tag);
        } else {
            bn_printf(w, fmt_disk, i, model_tag, cap);
        }
        found = 1;
    }
    if (!found)
        bn_printf(w, "  (no media attached)\n");
}

static void bn_probe_mscp(BnWriter *w, const char *ctrl_name)
{
    DEVICE *rq = find_dev("RQ");
    DEVICE *tq = find_dev("TQ");
    uint32 i;
    int found = 0;

    if (rq != NULL && !(rq->flags & DEV_DIS)) {
        for (i = 0; i < rq->numunits; i++) {
            UNIT *uptr = &rq->units[i];
            char cap[32];
            if (!(uptr->flags & UNIT_ATT) || (uptr->flags & UNIT_DIS))
                continue;
            if (w->len + 128u >= w->sz) {
                bn_printf(w, "  ... (output truncated)\n");
                return;
            }
            bn_fmt_cap(cap, sizeof(cap), bn_unit_bytes(uptr));
            bn_printf(w, "  ra%-3u (%s)  SIMH-NG VIRTUAL DISK   %-8s (disk)\n", i, ctrl_name, cap);
            found = 1;
        }
    }
    if (tq != NULL && !(tq->flags & DEV_DIS)) {
        for (i = 0; i < tq->numunits; i++) {
            UNIT *uptr = &tq->units[i];
            if (!(uptr->flags & UNIT_ATT) || (uptr->flags & UNIT_DIS))
                continue;
            if (w->len + 128u >= w->sz) {
                bn_printf(w, "  ... (output truncated)\n");
                return;
            }
            bn_printf(w, "  mu%-3u (%s)  SIMH-NG VIRTUAL TAPE   TK50     (tape)\n", i, ctrl_name);
            found = 1;
        }
    }
    if (!found)
        bn_printf(w, "  (no media attached)\n");
}

static const char *bn_tc_fb_desc(void)
{
    uint32 t = (mips_tc_fb_get_type != NULL) ? mips_tc_fb_get_type() : 1u;
    switch (t) {
    case 0u: return "PMAG-AA   MX  (Monochrome Frame Buffer, 1280x1024x1)";
    case 2u: return "PMAGB-BA  SFB (Smart Frame Buffer, 1280x1024x8)";
    case 3u: return "PMAG-JA   TFB (True Color Frame Buffer, 1280x1024x24)";
    default: return "PMAG-BA   CFB (Color Frame Buffer, 1024x864x8)";
    }
}

void mips_banner_snapshot(char *buf, size_t sz)
{
    BnWriter w;
    t_uint64 ram_bytes = (t_uint64)cpu_unit.capac;
    unsigned long ram_mb = (unsigned long)(ram_bytes >> 20);
    t_uint64 ram_base = MIPS_MACH_RAM_BASE;
    t_uint64 ram_end = ram_base + ((ram_bytes > 0) ? (ram_bytes - 1ULL) : 0ULL);
    uint32 ncpus = (mips_ncpus > 0u) ? mips_ncpus : 1u;
    char mac_str[32];

    w.buf = buf;
    w.sz = sz;
    w.len = 0;
    if (sz == 0)
        return;
    buf[0] = '\0';

#if defined(MIPS_MACH_IP22)
    {
        t_bool ng1_en = bn_dev_enabled("NG1");
        t_bool ng1_24 = (ip22_ng1_is_24bit != NULL) ? ip22_ng1_is_24bit() : FALSE;
        const uint8 *mac = (ip22_sq_get_mac != NULL) ? ip22_sq_get_mac() : NULL;
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, ':');

        bn_printf(&w, "\n");
        bn_box(&w, "simh-ng SGI IP22 (Indy / Indigo2) ARCS PROM V1.0 (Clean-Room HLE)",
               ng1_en ? (ng1_24 ? "Console: GIO64 NG1 (1280x1024x24)" : "Console: GIO64 NG1 (1280x1024x8)")
                      : "Console: Serial (IOC2 Z85230, 9600 8N1, VT100)");
        bn_printf(&w, "Running power-on diagnostics...\n");
        bn_printf(&w, "  CPU:   MIPS R4400SC / R4600 (%u CPU%s)                             OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:   MIPS R4010 / R4600FPC                                      OK\n");
        bn_printf(&w, "  MC:    Memory Controller (%lu MB DRAM, 0x%08llx - 0x%08llx)  OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  HPC3:  High-Performance Peripheral Controller 3                   OK\n");
        bn_printf(&w, "  INT2:  Interrupt Controller                                       OK\n");
        bn_printf(&w, "  IOC2:  Serial/Keyboard/Mouse/Parallel (Z85230 + 8042)             OK\n");
        bn_printf(&w, "  HAL2:  Audio subsystem                                            OK\n");
        bn_printf(&w, "  WD93:  WD33C93B SCSI controller (scsi(0))                         OK\n");
        bn_printf(&w, "  ENET:  Seeq 80C03 Ethernet (%s)                    OK\n", mac_str);
        if (ng1_en)
            bn_printf(&w, "  GIO64: XL %s Graphics (ng1 - 1280x1024x%s)                  OK\n",
                      ng1_24 ? "24-bit" : "8-bit ", ng1_24 ? "24" : "8 ");
        else
            bn_printf(&w, "  GIO64: (no graphics - serial console)                           OK\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (scsi(0))...\n");
        bn_probe_rz(&w,
                    "  scsi(0)disk(%u)rdisk(0)   %-26s %-8s (disk)\n",
                    "  scsi(0)cdrom(%u)rdisk(0)  %-26s %-8s (ro)\n",
                    "  scsi(0)tape(%u)rdisk(0)   %-26s          (tape)\n");
        if (bn_dev_enabled("HOSTFS")) {
            DEVICE *hf = find_dev("HOSTFS");
            if (hf && (hf->units[0].flags & UNIT_ATT))
                bn_printf(&w, "\nHOSTFS:  attached (%s)\n",
                          (hf->units[0].flags & UNIT_RO) ? "read-only" : "read-write");
        }
        bn_printf(&w, "\n");
    }

#elif defined(MIPS_MACH_MAGNUM)
    {
        t_bool fb_en = bn_dev_enabled("FB");
        t_bool mser_en = (magnum_mser_is_enabled != NULL) ? magnum_mser_is_enabled() : bn_dev_enabled("MSER");
        uint32 fb_mode = (magnum_fb_get_mode != NULL) ? magnum_fb_get_mode() : 0u;
        uint8 mac_buf[6] = { 0, 0, 0, 0, 0, 0 };
        const uint8 *mac = NULL;
        if (magnum_sonic_get_mac != NULL) {
            magnum_sonic_get_mac(mac_buf);
            mac = mac_buf;
        }
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, ':');

        bn_printf(&w, "\n");
        bn_box(&w, "simh-ng MIPS Magnum 4000 (R4000) ARC Firmware V1.0 (Clean-Room HLE)",
               fb_en ? ((fb_mode == 1u) ? "Console: Jaguar VXL (1024x768x8)" : "Console: Inmos G364 (1024x768x8)")
                     : "Console: Serial (COM1 16550A, 9600 8N1, VT100)");
        bn_printf(&w, "Running power-on diagnostics...\n");
        bn_printf(&w, "  CPU:   MIPS R4000PC/SC (%u CPU%s)                                  OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:   MIPS R4000FPC                                              OK\n");
        bn_printf(&w, "  MEM:   %lu MB RAM (0x%08llx - 0x%08llx)                    OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  DMA:   Jazz/Magnum R4030 I/O & DMA controller                     OK\n");
        bn_printf(&w, "  INT:   Interrupt Controller (EISA / Internal)                     OK\n");
        bn_printf(&w, "  RTC:   Dallas DS1287 Real-Time Clock                              OK\n");
        bn_printf(&w, "  SER:   Dual NS16550A Serial (tty0, tty1)                          OK\n");
        bn_printf(&w, "  KBD:   i8042 Keyboard/Mouse Controller                            OK\n");
        bn_printf(&w, "  SCSI:  NCR 53C94 SCSI controller (scsi(0))                        OK\n");
        bn_printf(&w, "  ENET:  DP83932 SONIC Ethernet (%s)                 OK\n", mac_str);
        if (fb_en)
            bn_printf(&w, "  VIDEO: %s                                OK\n",
                      (fb_mode == 1u) ? "Jaguar VXL / Framebuffer" : "Inmos G364 Framebuffer  ");
        else
            bn_printf(&w, "  VIDEO: (disabled - serial console)                                OK\n");
        bn_printf(&w, "\nProbing EISA bus (eisa(0))...\n");
        bn_printf(&w, "  slot 0: System Board (R4030 / I/O Hub)\n");
        if (mser_en)
            bn_printf(&w, "  slot 1: MSER 4-Port 16550A Serial + 4x USR 56K Modems (COM3-COM6)\n");
        else
            bn_printf(&w, "  slot 1: (empty)\n");
        bn_printf(&w, "  slot 2: (empty)\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (scsi(0))...\n");
        bn_probe_rz(&w,
                    "  scsi(0)disk(%u)rdisk(0)   %-26s %-8s (disk)\n",
                    "  scsi(0)cdrom(%u)rdisk(0)  %-26s %-8s (ro)\n",
                    "  scsi(0)tape(%u)rdisk(0)   %-26s          (tape)\n");
        if (bn_dev_enabled("HOSTFS")) {
            DEVICE *hf = find_dev("HOSTFS");
            if (hf && (hf->units[0].flags & UNIT_ATT))
                bn_printf(&w, "\nHOSTFS:  attached (%s)\n",
                          (hf->units[0].flags & UNIT_RO) ? "read-only" : "read-write");
        }
        bn_printf(&w, "\n");
    }

#elif defined(MIPS_MACH_NEWS5000)
    {
        t_bool xa_en = bn_dev_enabled("XA");
        const uint8 *mac = (news_sonic_get_mac != NULL) ? news_sonic_get_mac() : NULL;
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, ':');

        bn_printf(&w, "\n");
        bn_box(&w, "simh-ng Sony NEWS NWS-5000 (R4400) ROM Monitor V1.0 (Clean-Room HLE)",
               xa_en ? "Console: APbus XA / NWB-251 (1280x1024x8)"
                     : "Console: Serial (Z85C30, 9600 8N1, VT100)");
        bn_printf(&w, "Running power-on diagnostics...\n");
        bn_printf(&w, "  CPU:   MIPS R4400SC (%u CPU%s, Big-Endian)                         OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:   MIPS R4010                                                 OK\n");
        bn_printf(&w, "  MEM:   %lu MB RAM (0x%08llx - 0x%08llx)                   OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  APBUS: APbus System Controller (rev 1)                            OK\n");
        bn_printf(&w, "  RTC:   MK48T02 NVRAM / Real-Time Clock                            OK\n");
        bn_printf(&w, "  SER:   Z85C30 Dual Serial (tty0, tty1)                            OK\n");
        bn_printf(&w, "  KBD:   NEWS Keyboard / Mouse Controller                           OK\n");
        bn_printf(&w, "  SCSI:  Fast SCSI-2 Controller (scsi0)                             OK\n");
        bn_printf(&w, "  ENET:  DP83932 SONIC Ethernet (%s)                 OK\n", mac_str);
        if (xa_en)
            bn_printf(&w, "  VIDEO: NWB-251 / XA 1280x1024x8 Framebuffer                       OK\n");
        else
            bn_printf(&w, "  VIDEO: (disabled - serial console)                                OK\n");
        bn_printf(&w, "\nProbing APbus slots...\n");
        bn_printf(&w, "  slot 0: System Board (R4400 / APbus / I/O)\n");
        bn_printf(&w, "  slot 1: %s\n", xa_en ? "NWB-251 / XA Framebuffer (1280x1024x8)" : "(empty)");
        bn_printf(&w, "  slot 2: (empty)\n");
        bn_printf(&w, "  slot 3: (empty)\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (sd)...\n");
        bn_probe_rz(&w,
                    "  sd(0,%u,0)  %-26s %-8s (disk)\n",
                    "  sd(0,%u,0)  %-26s %-8s (ro)\n",
                    "  sd(0,%u,0)  %-26s          (tape)\n");
        bn_printf(&w, "\n");
    }

#elif defined(MIPS_MACH_ISIS)
    {
        uint32 i;
        unsigned long per_board = (ram_mb >= 4u) ? (ram_mb / 4u) : ram_mb;
        const uint8 *mac = (kn5800_xna_get_mac != NULL) ? kn5800_xna_get_mac() : NULL;
        t_bool xna_en = bn_dev_enabled("XNA");
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, '-');

        bn_printf(&w, "\nKN5800 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECsystem 5840 (%u-CPU SMP / MIPS R3000 @ 25 MHz)\n\n", ncpus);
        bn_box(&w, "simh-ng OpenKN5800 Firmware V1.0 (DECsystem 5800 / MIPS R3000 HLE)",
               "Console: Serial (SSC, 9600 8N1, VT100)");
        bn_printf(&w, "Initializing XMI backplane...\n");
        for (i = 0; i < ncpus; i++) {
            bn_printf(&w, "  XMI Node %u: T2014  CPU%u  (R3000 rev 2.0, 25 MHz, 64KB I / 64KB D)  OK\n",
                      i + 1u, i);
        }
        if (ram_mb >= 4u) {
            for (i = 0; i < 4u; i++) {
                bn_printf(&w, "  XMI Node %u: MS62A  %lu MB ECC Memory                              OK\n",
                          i + 5u, per_board);
            }
        } else {
            bn_printf(&w, "  XMI Node 5: MS62A  %lu MB ECC Memory                              OK\n",
                      ram_mb);
        }
        bn_printf(&w, "  Total system memory: %lu MB (0x%08llx - 0x%08llx)\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "\nProbing XMI-to-VAXBI adapters...\n");
        bn_printf(&w, "  XMI Node B: DWMBB  ->  VAXBI 0\n");
        if (bn_dev_enabled("RQ"))
            bn_printf(&w, "    BI 0, Node 0: KDM70 / KDB50 (SDI / MSCP Disk Controller)\n");
        if (xna_en)
            bn_printf(&w, "    BI 0, Node 2: DEBNI / DEMNA (xna0 - Ethernet Controller)\n");
        if (bn_dev_enabled("TQ"))
            bn_printf(&w, "    BI 0, Node 3: KDM70 / TQ (TMSCP Tape Controller)\n");
        bn_printf(&w, "\nProbing storage (MSCP / Tape)...\n");
        bn_probe_mscp(&w, "KDM70 / BI 0");
        if (xna_en)
            bn_printf(&w, "\nEthernet address: %s  (xna0 / DEBNI)\n", mac_str);
        bn_printf(&w, "\nSMP bring-up:\n");
        for (i = 0; i < ncpus; i++) {
            bn_printf(&w, "  CPU%u (%s) online\n",
                      i, (i == 0u) ? "primary  " : "secondary");
        }
        bn_printf(&w, "\n");
    }

#elif defined(MIPS_MACH_PMAX)
    {
        t_bool fb_en = bn_dev_enabled("FB");
        t_bool color = (kn01_fb_is_color != NULL) ? kn01_fb_is_color() : FALSE;
        const uint8 *mac = (mips_lance_get_mac != NULL) ? mips_lance_get_mac() : NULL;
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, '-');

        bn_printf(&w, "\nKN01 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECstation 3100 (PMAX / R2000-R3000 @ 16.67 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN01 Firmware V1.0 (DECstation 3100 / MIPS R3000 HLE)",
               fb_en ? (color ? "Console: Onboard pm0 (1024x864x8)" : "Console: Onboard pm0 (1024x864x1)")
                     : "Console: Serial (DC7085, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:   R2000/R3000 (16.67 MHz, 64KB I-cache, 64KB D-cache)        OK\n");
        bn_printf(&w, "  FPU:   R2010/R3010                                                OK\n");
        bn_printf(&w, "  MEM:   %lu MB RAM (0x%08llx - 0x%08llx)                   OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  DZ:    DC7085 4-line serial controller                            OK\n");
        bn_printf(&w, "  SCSI:  SII (System Interface IC)                                  OK\n");
        bn_printf(&w, "  LANCE: AM7990 Ethernet (%s)                       OK\n", mac_str);
        if (fb_en)
            bn_printf(&w, "  VIDEO: Onboard 1024x864x%s %s framebuffer (pm)                OK\n",
                      color ? "8" : "1", color ? "color" : "mono ");
        else
            bn_printf(&w, "  VIDEO: (disabled - serial console)                                OK\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (rz)...\n");
        bn_probe_rz(&w,
                    "  rz(0,%u,0)  %-26s %-8s (disk)\n",
                    "  rz(0,%u,0)  %-26s %-8s (ro)\n",
                    "  tz(0,%u,0)  %-26s          (tape)\n");
        bn_printf(&w, "\n");
    }

#elif defined(MIPS_MACH_MIPSMATE)
    {
        const uint8 *mac = (mips_lance_get_mac != NULL) ? mips_lance_get_mac() : NULL;
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, '-');

        bn_printf(&w, "\nKN230 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECsystem 5100 (MIPSmate / R3000 @ 20 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN230 Firmware V1.0 (DECsystem 5100 / MIPS R3000 HLE)",
               "Console: Serial (DC7085, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:   R3000 (20 MHz, 64KB I-cache, 64KB D-cache)                 OK\n");
        bn_printf(&w, "  FPU:   R3010                                                      OK\n");
        bn_printf(&w, "  MEM:   %lu MB RAM (0x%08llx - 0x%08llx)                   OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  DZ:    DC7085 4-line serial controller                            OK\n");
        bn_printf(&w, "  SCSI:  SII (System Interface IC)                                  OK\n");
        bn_printf(&w, "  LANCE: AM7990 Ethernet (%s)                       OK\n", mac_str);
        bn_printf(&w, "\nProbing SCSI bus 0 (rz)...\n");
        bn_probe_rz(&w,
                    "  rz(0,%u,0)  %-26s %-8s (disk)\n",
                    "  rz(0,%u,0)  %-26s %-8s (ro)\n",
                    "  tz(0,%u,0)  %-26s          (tape)\n");
        bn_printf(&w, "\n");
    }

#elif defined(MIPS_MACH_MIPSFAIR)
    {
        const uint8 *mac = (mips_lance_get_mac != NULL) ? mips_lance_get_mac() : NULL;
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, '-');

        bn_printf(&w, "\nKN210 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECsystem 5400/5500 (MIPSfair / R3000 @ 20/30 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN210 Firmware V1.0 (DECsystem 5400 / MIPS R3000 HLE)",
               "Console: Serial (SSC, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:   R3000/R3000A (20/30 MHz, 64KB I-cache, 64KB D-cache)       OK\n");
        bn_printf(&w, "  FPU:   R3010                                                      OK\n");
        bn_printf(&w, "  MEM:   %lu MB RAM (0x%08llx - 0x%08llx)                   OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  QBUS:  CQBIC Q22-bus controller                                   OK\n");
        bn_printf(&w, "  SSC:   CVAX System Support Chip                                   OK\n");
        bn_printf(&w, "  LANCE: AM7990 Ethernet (%s)                       OK\n", mac_str);
        bn_printf(&w, "\nProbing storage (MSCP / Tape)...\n");
        bn_probe_mscp(&w, "RQ / Q22");
        bn_printf(&w, "\n");
    }

#else
    /* TURBOchannel DECstations: ds5900, 3maxplus, 3max, 3min, maxine */
    {
        const uint8 *mac = (mips_lance_get_mac != NULL) ? mips_lance_get_mac() : NULL;
        t_bool fb_en = bn_dev_enabled("FB");
        t_bool xcfb_en = bn_dev_enabled("XCFB");
        t_bool ln1_en = bn_dev_enabled("LN1");
        bn_fmt_mac(mac_str, sizeof(mac_str), mac, '-');

#if defined(MIPS_MACH_MAXINE)
        bn_printf(&w, "\nKN02-CA/KN04-CA V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng Personal DECstation 5000/50 (MAXINE / R4000 @ 50 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN02-CA/KN04-CA Firmware V1.0 (MAXINE / MIPS HLE)",
               xcfb_en ? "Console: Onboard xcfb0 (1024x768x8)"
                       : "Console: Serial (SCC, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:    R3000A/R4000 (%u CPU%s)                                     OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:    R3010/R4010                                               OK\n");
        bn_printf(&w, "  MEM:    %lu MB RAM (0x%08llx - 0x%08llx)                  OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  IOASIC: MAXINE system controller                                  OK\n");
        bn_printf(&w, "  VIDEO:  %s\n",
                  xcfb_en ? "XCFEB onboard 1024x768x8 framebuffer (xcfb0)              OK"
                          : "(disabled - serial console)                               OK");
        bn_printf(&w, "\nProbing TURBOchannel slots...\n");
        bn_printf(&w, "  TC 0: %s\n", fb_en ? bn_tc_fb_desc() : "(empty)");
        bn_printf(&w, "  TC 1: %s\n", ln1_en ? "PMAD-AA   LANCE Ethernet (ln1)" : "(empty)");
        bn_printf(&w, "  TC 2: (empty - reserved/internal)\n");
        bn_printf(&w, "  TC 3: IOASIC    (system I/O, LANCE Ethernet, SCC serial, ASC SCSI)\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (3/rz)...\n");
        bn_probe_rz(&w,
                    "  3/rz%u/   %-26s %-8s (disk)\n",
                    "  3/rz%u/   %-26s %-8s (ro)\n",
                    "  3/tz%u/   %-26s          (tape)\n");
        bn_printf(&w, "\nEthernet address: %s  (3/tza / ln0)\n\n", mac_str);
#elif defined(MIPS_MACH_3MIN)
        bn_printf(&w, "\nKN02-BA/KN04-BA V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECstation 5000/150 (3MIN / R4000 @ 50 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN02-BA/KN04-BA Firmware V1.0 (3MIN / MIPS HLE)",
               fb_en ? "Console: TURBOchannel FB (TC 0)"
                     : "Console: Serial (SCC, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:    R3000A/R4000 (%u CPU%s)                                     OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:    R3010/R4010                                               OK\n");
        bn_printf(&w, "  MEM:    %lu MB ECC RAM (0x%08llx - 0x%08llx)              OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  IOASIC: 3MIN system controller                                    OK\n");
        bn_printf(&w, "\nProbing TURBOchannel slots...\n");
        bn_printf(&w, "  TC 0: %s\n", fb_en ? bn_tc_fb_desc() : "(empty)");
        bn_printf(&w, "  TC 1: %s\n", ln1_en ? "PMAD-AA   LANCE Ethernet (ln1)" : "(empty)");
        bn_printf(&w, "  TC 2: (empty)\n");
        bn_printf(&w, "  TC 3: IOASIC    (system I/O, LANCE Ethernet, SCC serial, ASC SCSI)\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (3/rz)...\n");
        bn_probe_rz(&w,
                    "  3/rz%u/   %-26s %-8s (disk)\n",
                    "  3/rz%u/   %-26s %-8s (ro)\n",
                    "  3/tz%u/   %-26s          (tape)\n");
        bn_printf(&w, "\nEthernet address: %s  (3/tza / ln0)\n\n", mac_str);
#elif defined(MIPS_MACH_3MAX)
        bn_printf(&w, "\nKN02 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECstation 5000/200 (3MAX / R3000 @ 25 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN02 Firmware V1.0 (DECstation 5000/200 / MIPS HLE)",
               fb_en ? "Console: TURBOchannel FB (TC 0)"
                     : "Console: Serial (DC7085, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:  R3000 (25 MHz, 64KB I-cache, 64KB D-cache)                  OK\n");
        bn_printf(&w, "  FPU:  R3010                                                       OK\n");
        bn_printf(&w, "  MEM:  %lu MB ECC RAM (0x%08llx - 0x%08llx)                OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  CSR:  KN02 system controller                                      OK\n");
        bn_printf(&w, "\nProbing TURBOchannel slots...\n");
        bn_printf(&w, "  TC 0: %s\n", fb_en ? bn_tc_fb_desc() : "(empty)");
        bn_printf(&w, "  TC 1: %s\n", ln1_en ? "PMAD-AA   LANCE Ethernet (ln1)" : "(empty)");
        bn_printf(&w, "  TC 2: (empty)\n");
        bn_printf(&w, "  TC 5: PMAZ-AA   ASC SCSI controller\n");
        bn_printf(&w, "  TC 6: PMAD-AA   LANCE Ethernet (ln0)\n");
        bn_printf(&w, "  TC 7: DC7085    4-line serial controller\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (5/rz)...\n");
        bn_probe_rz(&w,
                    "  5/rz%u/   %-26s %-8s (disk)\n",
                    "  5/rz%u/   %-26s %-8s (ro)\n",
                    "  5/tz%u/   %-26s          (tape)\n");
        bn_printf(&w, "\nEthernet address: %s  (6/tza / ln0)\n\n", mac_str);
#elif defined(MIPS_MACH_3MAXPLUS)
        bn_printf(&w, "\nKN03 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECstation 5000/240 (3MAX+ / R3000A @ 40 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN03 Firmware V1.0 (DECstation 5000/240 / MIPS HLE)",
               fb_en ? "Console: TURBOchannel FB (TC 0)"
                     : "Console: Serial (SCC, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:    R3000A/R4400 (%u CPU%s)                                     OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:    R3010/R4010                                               OK\n");
        bn_printf(&w, "  MEM:    %lu MB ECC RAM (0x%08llx - 0x%08llx)              OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  IOASIC: KN03 system controller                                    OK\n");
        bn_printf(&w, "\nProbing TURBOchannel slots...\n");
        bn_printf(&w, "  TC 0: %s\n", fb_en ? bn_tc_fb_desc() : "(empty)");
        bn_printf(&w, "  TC 1: %s\n", ln1_en ? "PMAD-AA   LANCE Ethernet (ln1)" : "(empty)");
        bn_printf(&w, "  TC 2: (empty)\n");
        bn_printf(&w, "  TC 3: IOASIC    (system I/O, LANCE Ethernet, SCC serial, ASC SCSI)\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (5/rz)...\n");
        bn_probe_rz(&w,
                    "  5/rz%u/   %-26s %-8s (disk)\n",
                    "  5/rz%u/   %-26s %-8s (ro)\n",
                    "  5/tz%u/   %-26s          (tape)\n");
        bn_printf(&w, "\nEthernet address: %s  (5/tza / ln0)\n\n", mac_str);
#else /* ds5900 / KN05 */
        bn_printf(&w, "\nKN05 V1.0  (Clean-Room HLE)\n");
        bn_printf(&w, "simh-ng DECsystem 5900-260 (3MAX+ / R4400SC @ 60 MHz)\n\n");
        bn_box(&w, "simh-ng OpenKN05 Firmware V1.0 (DECsystem 5900-260 / R4400 HLE)",
               fb_en ? "Console: TURBOchannel FB (TC 0)"
                     : "Console: Serial (SCC, 9600 8N1, VT100)");
        bn_printf(&w, "Self-test diagnostics...\n");
        bn_printf(&w, "  CPU:    R4400SC (%u CPU%s, 60 MHz, 16KB I / 8KB D / 1MB L2)         OK\n",
                  ncpus, (ncpus == 1u) ? "" : "s");
        bn_printf(&w, "  FPU:    R4010                                                     OK\n");
        bn_printf(&w, "  MEM:    %lu MB ECC RAM (0x%08llx - 0x%08llx)              OK\n",
                  ram_mb, (unsigned long long)ram_base, (unsigned long long)ram_end);
        bn_printf(&w, "  IOASIC: KN05 system controller                                    OK\n");
        bn_printf(&w, "\nProbing TURBOchannel slots...\n");
        bn_printf(&w, "  TC 0: %s\n", fb_en ? bn_tc_fb_desc() : "(empty)");
        bn_printf(&w, "  TC 1: %s\n", ln1_en ? "PMAD-AA   LANCE Ethernet (ln1)" : "(empty)");
        bn_printf(&w, "  TC 2: (empty)\n");
        bn_printf(&w, "  TC 3: IOASIC    (system I/O, LANCE Ethernet, SCC serial, ASC SCSI)\n");
        bn_printf(&w, "\nProbing SCSI bus 0 (5/rz)...\n");
        bn_probe_rz(&w,
                    "  5/rz%u/   %-26s %-8s (disk)\n",
                    "  5/rz%u/   %-26s %-8s (ro)\n",
                    "  5/tz%u/   %-26s          (tape)\n");
        bn_printf(&w, "\nEthernet address: %s  (5/tza / ln0)\n\n", mac_str);
#endif
        (void)xcfb_en;
        (void)ln1_en;
    }
#endif

    /* Normalize trailing silence */
    if (w.len >= w.sz)
        w.len = w.sz - 1u;
    w.buf[w.len] = '\0';
}

uint32 mips_banner_read(uint32 off)
{
    switch (off & 0x0Cu) {
    case BANNER_REG_MAGIC:
        return BANNER_MAGIC_VAL;
    case BANNER_REG_CTRL:
        return (banner_pos < banner_len) ? (uint32)(banner_len - banner_pos) : 0u;
    case BANNER_REG_DATA:
        if (banner_pos < banner_len)
            return (uint32)(unsigned char)banner_buf[banner_pos++];
        return 0u;
    case BANNER_REG_LEN:
        return (uint32)banner_len;
    default:
        return 0u;
    }
}

void mips_banner_write(uint32 off, uint32 val)
{
    if ((off & 0x0Cu) == BANNER_REG_CTRL) {
        if (val == 0u) {
            mips_banner_snapshot(banner_buf, sizeof(banner_buf));
            banner_len = strlen(banner_buf);
            banner_pos = 0;
        } else if (val == 1u) {
            banner_pos = 0;
        }
    }
}
