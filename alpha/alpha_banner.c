/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_banner.c: Dynamic Clean-Room Firmware Boot Banner & Probe (FB-021)
 *
 * Emits concise, dynamic OpenSRM / AlphaBIOS boot banners populated strictly
 * from live simulator configuration and attached devices (CPU model/MHz/SMP,
 * MEMSIZE-derived memory arrays, enabled PCI/TURBOchannel devices, attached
 * storage units with computed capacities, live NIC MAC address, and console
 * environment variables).
 */

#include "alpha_defs.h"
#include "alpha_banner.h"
#include "alpha_smp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

extern uint32 pal_type;
extern uint32 cpu_model;
extern t_uint64 PC;
extern uint32 pal_mode;

static t_bool banner_printed = FALSE;

static t_bool dev_is_enabled (const char *name)
{
DEVICE *dptr = find_dev (name);
if (dptr == NULL)
    return FALSE;
return ((dptr->flags & DEV_DIS) == 0);
}

static t_bool banner_use_ansi_color (void)
{
const char *no_color = getenv ("NO_COLOR");
if (no_color != NULL && no_color[0] != '\0')
    return FALSE;
#if defined(_WIN32)
if (_isatty (_fileno (stdout)))
    return TRUE;
#else
if (isatty (STDOUT_FILENO))
    return TRUE;
#endif
return FALSE;
}

static void print_bsd_box (const char *title, t_bool arc_style)
{
/* STYLE_GUIDE.md §1.3: canonical 6-line compact side-by-side Interlocking S-Diamond.
 * Pure 7-bit monochrome ASCII on redirected/PTY/os_regress streams; ANSI TrueColor
 * strictly on interactive host TTYs when NO_COLOR is unset.
 */
t_bool color = banner_use_ansi_color ();
const char *c_dec = color ? "\x1b[38;2;138;21;56m"  : "";   /* #8A1538 */
const char *c_sun = color ? "\x1b[38;2;83;66;146m"  : "";   /* #534292 */
const char *c_sgi = color ? "\x1b[38;2;8;145;178m"  : "";   /* #0891B2 */
const char *c_x86 = color ? "\x1b[38;2;245;158;11m" : "";   /* #F59E0B */
const char *c_rst = color ? "\x1b[0m"               : "";
const char *console_line = arc_style ? "Console: AlphaBIOS / ARC" : "Console: OpenSRM (VT100)";

sim_printf ("\r\n");
sim_printf ("     %s___%s%s___%s     %s\r\n",
            c_dec, c_rst, c_sun, c_rst, title);
sim_printf ("   %s/###/%s%s\\###\\%s   (C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)\r\n",
            c_dec, c_rst, c_sun, c_rst);
sim_printf ("  %s|###|%s%s\\_ \\##|%s  Licensed under the BSD 3-Clause License\r\n",
            c_dec, c_rst, c_sun, c_rst);
sim_printf ("  %s|###\\%s %s_\\/##|%s  SPDX-License-Identifier: BSD-3-Clause\r\n",
            c_sgi, c_rst, c_x86, c_rst);
sim_printf ("   %s\\###\\%s%s/###/%s   Upstream SIMH components MIT licensed.\r\n",
            c_sgi, c_rst, c_x86, c_rst);
sim_printf ("     %s---%s%s---%s     %s\r\n\r\n",
            c_sgi, c_rst, c_x86, c_rst, console_line);
}

static void format_capacity (t_addr capac, t_bool is_cdrom, t_bool is_tape,
                             char *out, size_t out_sz)
{
double mb;
if (is_cdrom) {
    snprintf (out, out_sz, "CD-ROM");
    return;
    }
if (is_tape) {
    snprintf (out, out_sz, "TAPE");
    return;
    }
if (capac == 0) {
    snprintf (out, out_sz, "0 MB");
    return;
    }
mb = (double) capac / (1024.0 * 1024.0);
if (mb >= 1024.0)
    snprintf (out, out_sz, "%.1f GB", mb / 1024.0);
else
    snprintf (out, out_sz, "%.0f MB", mb);
}

static void print_memory_arrays (uint32 total_mb, const char *mod_type, uint32 sticks_per_array)
{
uint32 a0, a1, stick;

if (total_mb >= 128u) {
    a0 = total_mb / 2u;
    a1 = total_mb - a0;
    stick = a0 / sticks_per_array;
    sim_printf ("  Testing memory array 0 (%ux %uMB %s): %u MB OK\r\n",
                sticks_per_array, stick, mod_type, a0);
    stick = a1 / sticks_per_array;
    sim_printf ("  Testing memory array 1 (%ux %uMB %s): %u MB OK\r\n",
                sticks_per_array, stick, mod_type, a1);
    }
else {
    stick = (total_mb >= sticks_per_array) ? (total_mb / sticks_per_array) : total_mb;
    sim_printf ("  Testing memory array 0 (%ux %uMB %s): %u MB OK\r\n",
                sticks_per_array, stick, mod_type, total_mb);
    }
sim_printf ("  Total system memory: %u MB\r\n\r\n", total_mb);
}

static t_bool print_attached_units (const char *dev_name, const char *srm_prefix,
                                    const char *bus_suffix, t_bool is_tape,
                                    const char *arc_prefix)
{
DEVICE *dptr = find_dev (dev_name);
uint32 i;
t_bool any = FALSE;

if (dptr == NULL || (dptr->flags & DEV_DIS) || dptr->units == NULL)
    return FALSE;
for (i = 0; i < dptr->numunits; i++) {
    UNIT *uptr = &dptr->units[i];
    t_bool is_cdrom = (!is_tape && uptr->u3 != 0);
    const char *kind = is_tape ? "SIMH-NG VIRTUAL TAPE " :
                       (is_cdrom ? "SIMH-NG VIRTUAL CDROM" : "SIMH-NG VIRTUAL DISK ");
    char cap[32];
    char dev_id[128];
    char short_id[32];

    if ((uptr->flags & UNIT_ATT) == 0)
        continue;
    format_capacity (uptr->capac, is_cdrom, is_tape, cap, sizeof (cap));
    if (arc_prefix != NULL) {
        if (strcmp (arc_prefix, "multi") == 0)
            snprintf (dev_id, sizeof (dev_id), "multi(0)disk(%u)%s(0)",
                      i, is_cdrom ? "cdrom" : "rdisk");
        else
            snprintf (dev_id, sizeof (dev_id), "scsi(0)%s(%u)rdisk(0)",
                      is_cdrom ? "cdrom" : "disk", i);
        sim_printf ("  %-24s %s  %s\r\n", dev_id, kind, cap);
        }
    else {
        snprintf (dev_id, sizeof (dev_id), "%s%u00.%u.%s",
                  srm_prefix, i, i, bus_suffix);
        if (i == 0)
            snprintf (dev_id, sizeof (dev_id), "%s0.0.%s", srm_prefix, bus_suffix);
        snprintf (short_id, sizeof (short_id), "%s%u00",
                  (strcmp (srm_prefix, "dqa") == 0) ? "DQA" :
                  ((strcmp (srm_prefix, "mka") == 0) ? "MKA" :
                   ((strcmp (srm_prefix, "mkt") == 0) ? "MKT" : "DKA")), i);
        if (i == 0)
            snprintf (short_id, sizeof (short_id), "%s0",
                      (strcmp (srm_prefix, "dqa") == 0) ? "DQA" :
                      ((strcmp (srm_prefix, "mka") == 0) ? "MKA" :
                       ((strcmp (srm_prefix, "mkt") == 0) ? "MKT" : "DKA")));
        sim_printf ("  %-18s %-7s %s  %s\r\n", dev_id, short_id, kind, cap);
        }
    any = TRUE;
    }
return any;
}

static const char *first_attached_bootdev (const char *dev_name, const char *srm_prefix,
                                           const char *bus_suffix)
{
static char bootdev[160];
DEVICE *dptr = find_dev (dev_name);
uint32 i;

if (dptr == NULL || (dptr->flags & DEV_DIS) || dptr->units == NULL)
    return NULL;
for (i = 0; i < dptr->numunits; i++) {
    if ((dptr->units[i].flags & UNIT_ATT) != 0) {
        if (i == 0)
            snprintf (bootdev, sizeof (bootdev), "%s0.0.%s", srm_prefix, bus_suffix);
        else
            snprintf (bootdev, sizeof (bootdev), "%s%u00.%u.%s", srm_prefix, i, i, bus_suffix);
        return bootdev;
        }
    }
return NULL;
}

static void print_smp_bringup (void)
{
uint32 i;
sim_printf ("CPU 0 booting\r\n");
for (i = 1u; i < alpha_ncpus && i < ALPHA_MAX_CPUS; i++)
    sim_printf ("CPU %u starting secondary console... OK\r\n", i);
sim_printf ("\r\n");
}

static void print_srm_env (const char *bootdev, const char *console_str,
                           const char *os_type)
{
sim_printf ("Console Environment:\r\n");
sim_printf ("  auto_action      HALT\r\n");
sim_printf ("  bootdef_dev      %s\r\n", (bootdev != NULL) ? bootdev : "(none)");
sim_printf ("  boot_osflags     0,0\r\n");
sim_printf ("  console          %s\r\n", console_str);
sim_printf ("  os_type          %s\r\n\r\n", os_type);
sim_printf ("Type 'help' for a list of commands.\r\n");
}

static t_bool print_h1_attached_units (const char *dev_name, const char *srm_prefix,
                                       const char *short_prefix, const char *bus_suffix)
{
DEVICE *dptr = find_dev (dev_name);
uint32 i;
t_bool any = FALSE;

if (dptr == NULL || (dptr->flags & DEV_DIS) || dptr->units == NULL)
    return FALSE;
for (i = 0; i < dptr->numunits; i++) {
    UNIT *uptr = &dptr->units[i];
    t_bool is_tape = (strcmp (dev_name, "SYM") == 0 && uptr->u4 != 0);
    t_bool is_cdrom = (!is_tape && uptr->u3 != 0);
    const char *kind = is_tape ? "SIMH-NG VIRTUAL TAPE " :
                       (is_cdrom ? "SIMH-NG VIRTUAL CDROM" : "SIMH-NG VIRTUAL DISK ");
    char cap[32];
    char dev_id[128];
    char short_id[32];

    if ((uptr->flags & UNIT_ATT) == 0)
        continue;
    if (!any) {
        sim_printf ("\r\nprobing %s0.0.%s (%s bus 0)\r\n", srm_prefix, bus_suffix, dev_name);
        any = TRUE;
        }
    format_capacity (uptr->capac, is_cdrom, is_tape, cap, sizeof (cap));
    snprintf (dev_id, sizeof (dev_id), "%s%u.%u.%s", srm_prefix, i, i, bus_suffix);
    snprintf (short_id, sizeof (short_id), "%s%u", short_prefix, i);
    sim_printf ("  %-18s %-7s %s  %s\r\n", dev_id, short_id, kind, cap);
    }
return any;
}

static const char *srm_os_type (void)
{
if (pal_type == PAL_VMS)
    return "OpenVMS";
if (pal_type == PAL_NT)
    return "NT";
return "UNIX";
}

#ifdef ALPHA_CLIPPER
#include "alpha_sys_defs.h"
static void clipper_banner_probe_hose (uint32 bus, t_bool *gfx_out, t_bool *any_out)
{
uint32 slot;
t_bool any = FALSE;
for (slot = 0u; slot < 32u; slot++) {
    uint32 id = clipper_pci_cfg_probe (bus, slot, 0u, 0x00u, L_LONG);
    uint32 vid = id & 0xFFFFu;
    uint32 did = (id >> 16) & 0xFFFFu;
    if (id == 0xFFFFFFFFu || id == 0x00000000u || vid == 0xFFFFu)
        continue;
    if (!any) {
        sim_printf ("\r\nprobing Hose %u, PCI\r\n", bus);
        any = TRUE;
        }
    if (vid == 0x1080u && did == 0xC693u)
        sim_printf ("  bus %u, slot %u - Cypress CY82C693 PCI-ISA Bridge\r\n", bus, slot);
    else if (vid == 0x1095u && did == 0x0646u)
        sim_printf ("  bus %u, slot %u - CMD646 PCI-IDE Controller (pqa0.0.0.%u.%u)\r\n", bus, slot, slot, bus);
    else if (vid == 0x1077u && did == 0x1020u)
        sim_printf ("  bus %u, slot %u - QLogic ISP1020 Fast-Wide SCSI (pka0.7.0.%u.%u)\r\n", bus, slot, slot, bus);
    else if (vid == 0x1011u && (did == 0x0019u || did == 0x0009u || did == 0x0002u))
        sim_printf ("  bus %u, slot %u - DECchip 21143 Ethernet (ewa0.0.0.%u.%u)\r\n", bus, slot, slot, bus);
    else if (vid == 0x1415u && did == 0x9501u)
        sim_printf ("  bus %u, slot %u - Oxford OX16PCI954 4-Port Serial (mser0)\r\n", bus, slot);
    else if (vid == 0x1000u && did == 0x000Fu)
        sim_printf ("  bus %u, slot %u - Symbios 53C875 UltraSCSI (sym0)\r\n", bus, slot);
    else if (vid == 0x1069u && (did == 0x0001u || did == 0x0002u))
        sim_printf ("  bus %u, slot %u - Mylex DAC960 RAID Controller (kz0)\r\n", bus, slot);
    else {
        uint32 cls = clipper_pci_cfg_probe (bus, slot, 0u, 0x08u, L_LONG);
        if (((cls >> 24) & 0xFFu) == 0x03u) {
            sim_printf ("  bus %u, slot %u - %s (vga0.0.0.%u.%u)\r\n",
                        bus, slot, alpha_vga_model_desc (), slot, bus);
            if (gfx_out != NULL) *gfx_out = alpha_vga_is_graphics_console ();
            }
        else {
            sim_printf ("  bus %u, slot %u - PCI Device %04X:%04X\r\n", bus, slot, vid, did);
            }
        }
    }
if (any_out != NULL) *any_out = any;
}
#endif

#ifdef ALPHA_TURBOLASER
#include "alpha_sys_defs.h"
static void turbolaser_banner_probe_hose (uint32 bus)
{
uint32 slot;
t_bool any = FALSE;
for (slot = 0u; slot < 32u; slot++) {
    uint32 id = turbolaser_pci_cfg_probe (bus, slot, 0u, 0x00u, L_LONG);
    uint32 vid = id & 0xFFFFu;
    uint32 did = (id >> 16) & 0xFFFFu;
    if (id == 0xFFFFFFFFu || id == 0x00000000u || vid == 0xFFFFu)
        continue;
    if (!any) {
        sim_printf ("\r\nprobing KFTIA/DWLPB Hose %u, PCI\r\n", bus);
        any = TRUE;
        }
    if (vid == 0x1077u && did == 0x1020u)
        sim_printf ("  hose %u, slot %u - QLogic ISP1020 Fast-Wide SCSI (pka0.7.0.%u.%u)\r\n", bus, slot, slot, bus);
    else if (vid == 0x1000u && did == 0x000Fu)
        sim_printf ("  hose %u, slot %u - Symbios 53C875 Wide UltraSCSI (pkb0.7.0.%u.%u)\r\n", bus, slot, slot, bus);
    else if (vid == 0x1011u && (did == 0x0019u || did == 0x0009u || did == 0x0002u))
        sim_printf ("  hose %u, slot %u - DECchip 21143 Fast Ethernet (ewa0.0.0.%u.%u)\r\n", bus, slot, slot, bus);
    else if (vid == 0x1415u && did == 0x9501u)
        sim_printf ("  hose %u, slot %u - Oxford OX16PCI954 4-Port Serial (mser0)\r\n", bus, slot);
    else
        sim_printf ("  hose %u, slot %u - PCI Device %04X:%04X\r\n", bus, slot, vid, did);
    }
}
#endif

static void print_palcode_summary (void)
{
sim_printf ("Loading clean-room PALcode...\r\n");
if (pal_type == PAL_VMS) {
    sim_printf ("  VMS   PALcode (HLE) installed at 0x0000000000010000\r\n");
    sim_printf ("  OSF/1 PALcode (HLE) resident (inactive)\r\n");
    }
else if (pal_type == PAL_NT) {
    sim_printf ("  NT    PALcode (HLE) installed at 0x0000000000010000\r\n");
    sim_printf ("  OSF/1 PALcode (HLE) resident (inactive)\r\n");
    }
else {
    sim_printf ("  OSF/1 PALcode (HLE) installed at 0x0000000000010000\r\n");
    sim_printf ("  VMS   PALcode (HLE) resident (inactive)\r\n");
    }
sim_printf ("  HWRPB constructed at 0x0000000000008000\r\n");
sim_printf ("  Transferring control to Clean-Room SRM Console...\r\n");
}

void alpha_banner_reset (void)
{
banner_printed = FALSE;
}

void alpha_banner_print (void)
{
const ALPHA_CPUTAB *m = &alpha_cpu_tab[(cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u];
uint32 total_mb = (uint32) (MEMSIZE >> 20);
uint8 mac[6];
t_bool has_mac = FALSE;
const char *bootdev = NULL;
t_bool gfx = FALSE;
char title[160];

#ifdef ALPHA_CLIPPER
sim_printf ("simh-ng %s  (Clipper HLE)\r\n", m->desc);
sim_printf ("Clean-Room SROM/SRM V1.0  --  %s  CPU0 @ %u MHz\r\n\r\n", m->name, m->mhz);
sim_printf ("Initializing Tsunami/Typhoon core logic...\r\n");
sim_printf ("  Cchip  rev 4  |  Dchip  rev 4  |  Pchip0 rev 4%s\r\n",
            m->dual_pchip ? "  |  Pchip1 rev 4" : "");
print_memory_arrays (total_mb, "ECC DIMM", 4u);
print_palcode_summary ();
snprintf (title, sizeof (title), "simh-ng OpenSRM Console V1.0 (%s / Clipper HLE)", m->name);
print_bsd_box (title, FALSE);

{
t_bool any_h1 = FALSE;
clipper_banner_probe_hose (0u, &gfx, NULL);
clipper_banner_probe_hose (1u, &gfx, &any_h1);
if (dev_is_enabled ("HSZ")) {
    if (!any_h1)
        sim_printf ("\r\nprobing Hose 1, PCI\r\n");
    sim_printf ("  bus 0, slot 3 - Digital RAID Controller (hsz0)\r\n");
    }
}
sim_printf ("\r\nprobing pka0.7.0.2.0 (SCSI bus 0)\r\n");
if (!print_attached_units ("DKA", "dka", "0.2.0", FALSE, NULL))
    sim_printf ("  (no SCSI devices attached)\r\n");
if (dev_is_enabled ("TZ"))
    (void) print_attached_units ("TZ", "mka", "0.2.0", TRUE, NULL);
if (dev_is_enabled ("IDE")) {
    sim_printf ("\r\nprobing pqa0.0.0.6.0 (IDE bus 0)\r\n");
    if (!print_attached_units ("IDE", "dqa", "0.6.0", FALSE, NULL))
        sim_printf ("  (no IDE devices attached)\r\n");
    }
if (dev_is_enabled ("KZ"))
    (void) print_h1_attached_units ("KZ", "kz", "KZ", "0.5.0");
if (dev_is_enabled ("HSZ"))
    (void) print_h1_attached_units ("HSZ", "hsz", "HSZ", "0.3.1");
if (dev_is_enabled ("SYM")) {
    uint32 sb = 0u, sd = 9u;
    char sbuf[32];
    sym_get_slot (&sb, &sd);
    snprintf (sbuf, sizeof (sbuf), "0.%u.%u", sd, sb);
    (void) print_h1_attached_units ("SYM", "sym", "SYM", sbuf);
    if (dev_is_enabled ("SYMT"))
        (void) print_attached_units ("SYMT", "mkt", sbuf, TRUE, NULL);
    }
if (dev_is_enabled ("TU")) {
    has_mac = alpha_tulip_get_mac (mac);
    sim_printf ("\r\nprobing ewa0.0.0.3.0 (DEC 21143)\r\n");
    if (has_mac)
        sim_printf ("  MAC address: %02X-%02X-%02X-%02X-%02X-%02X  |  Mode: Auto-Negotiate (100BaseTX-FD)\r\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    else
        sim_printf ("  (not attached)\r\n");
    }
sim_printf ("\r\n");
print_smp_bringup ();
bootdev = first_attached_bootdev ("DKA", "dka", "0.2.0");
if (bootdev == NULL)
    bootdev = first_attached_bootdev ("IDE", "dqa", "0.6.0");
print_srm_env (bootdev, gfx ? "graphics" : "serial", srm_os_type ());

#elif defined(ALPHA_ALCOR)
sim_printf ("simh-ng %s  (Alcor HLE)\r\n", m->desc);
sim_printf ("Clean-Room SROM/SRM V1.0  --  %s  CPU0 @ %u MHz\r\n\r\n", m->name, m->mhz);
sim_printf ("Initializing CIA core logic...\r\n");
sim_printf ("  CIA rev 1  |  21172 System Controller  |  PCI Hose 0\r\n");
print_memory_arrays (total_mb, "ECC SIMM", 4u);
print_palcode_summary ();
snprintf (title, sizeof (title), "simh-ng OpenSRM Console V1.0 (%s / Alcor HLE)", m->name);
print_bsd_box (title, FALSE);

sim_printf ("probing Hose 0, PCI\r\n");
sim_printf ("  bus 0, slot 6  - QLogic ISP1020 Fast-Wide SCSI (pka0.7.0.6.0)\r\n");
sim_printf ("  bus 0, slot 7  - Intel 82378IB PCI-ISA Bridge (SIO)\r\n");
if (dev_is_enabled ("TU"))
    sim_printf ("  bus 0, slot 8  - DECchip 21040/21143 Ethernet (ewa0.0.0.8.0)\r\n");
if (dev_is_enabled ("MSER"))
    sim_printf ("  bus 0, slot 9  - Oxford OX16PCI954 4-Port Serial (mser0)\r\n");
if (dev_is_enabled ("VGA")) {
    sim_printf ("  bus 0, slot 12 - %s (vga0.0.0.12.0)\r\n", alpha_vga_model_desc ());
    gfx = alpha_vga_is_graphics_console ();
    }
sim_printf ("\r\nprobing pka0.7.0.6.0 (SCSI bus 0)\r\n");
if (!print_attached_units ("DKA", "dka", "0.6.0", FALSE, NULL))
    sim_printf ("  (no SCSI devices attached)\r\n");
if (dev_is_enabled ("TZ"))
    (void) print_attached_units ("TZ", "mka", "0.6.0", TRUE, NULL);
if (dev_is_enabled ("TU")) {
    has_mac = alpha_tulip_get_mac (mac);
    sim_printf ("\r\nprobing ewa0.0.0.8.0 (DEC 21040/21143)\r\n");
    if (has_mac)
        sim_printf ("  MAC address: %02X-%02X-%02X-%02X-%02X-%02X  |  Mode: Auto-Negotiate (100BaseTX-FD)\r\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    else
        sim_printf ("  (not attached)\r\n");
    }
sim_printf ("\r\n");
print_smp_bringup ();
bootdev = first_attached_bootdev ("DKA", "dka", "0.6.0");
print_srm_env (bootdev, gfx ? "graphics" : "serial", srm_os_type ());

#elif defined(ALPHA_DEC3000)
sim_printf ("simh-ng %s  (Sandpiper HLE)\r\n", m->desc);
sim_printf ("Clean-Room SROM/SRM V1.0  --  %s  CPU0 @ %u MHz\r\n\r\n", m->name, m->mhz);
sim_printf ("Initializing IOASIC core logic...\r\n");
sim_printf ("  IOASIC rev 2  |  TURBOchannel Backplane  |  6 Slots (TC 0-5)\r\n");
print_memory_arrays (total_mb, "ECC SIMM", 4u);
print_palcode_summary ();
snprintf (title, sizeof (title), "simh-ng OpenSRM Console V1.0 (%s / Sandpiper HLE)", m->name);
print_bsd_box (title, FALSE);

sim_printf ("Probing TURBOchannel slots...\r\n");
sim_printf ("  TC 0: (empty)\r\n");
sim_printf ("  TC 1: (empty)\r\n");
sim_printf ("  TC 2: (empty)\r\n");
sim_printf ("  TC 3: (empty)\r\n");
if (alpha_dec3000_cfb_enabled ()) {
    sim_printf ("  TC 4: PMAGB-BA  SFB (Smart Frame Buffer, 1280x1024x8)\r\n");
    gfx = TRUE;
    }
else {
    sim_printf ("  TC 4: (empty)\r\n");
    }
sim_printf ("  TC 5: IOASIC    (system I/O, LANCE Ethernet, SCC serial, ASC SCSI)\r\n");

sim_printf ("\r\nProbing SCSI bus 0 (pka0 / TC 5)...\r\n");
if (!print_attached_units ("DKA", "dka", "0.5.0", FALSE, NULL))
    sim_printf ("  (no SCSI devices attached)\r\n");
if (dev_is_enabled ("TZ"))
    (void) print_attached_units ("TZ", "mka", "0.5.0", TRUE, NULL);
if (dev_is_enabled ("LN")) {
    has_mac = alpha_dec3000_get_ln_mac (mac);
    sim_printf ("\r\nProbing eza0 / ewa0 (LANCE Ethernet, TC 5)...\r\n");
    if (has_mac)
        sim_printf ("  MAC address: %02X-%02X-%02X-%02X-%02X-%02X  |  Mode: AUI / 10BaseT\r\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    else
        sim_printf ("  (not attached)\r\n");
    }
sim_printf ("\r\n");
print_smp_bringup ();
bootdev = first_attached_bootdev ("DKA", "dka", "0.5.0");
print_srm_env (bootdev, gfx ? "graphics" : "serial", srm_os_type ());

#elif defined(ALPHA_TURBOLASER)
{
uint32 n;
t_uint64 ms7cc_total = 0ULL;
t_bool is_8200 = (cpu_model == MOD_TL_8200_5_440 || cpu_model == MOD_TL_8200_5_625);
sim_printf ("simh-ng DEC AlphaServer %s (TurboLaser)\r\n", is_8200 ? "8200" : "8400");
sim_printf ("Clean-Room SROM/SRM V1.0  --  %s  CPU0 @ %u MHz\r\n\r\n", m->name, m->mhz);
sim_printf ("Probing TLSB backplane nodes 0-8...\r\n");
for (n = 0u; n < 9u; n++) {
    uint32 tldev = turbolaser_tlsb_read_tldev (n);
    uint32 dtype = tldev & 0xFFFFu;
    if (dtype == 0x8011u || dtype == 0x8014u || (dtype & 0x8000u) != 0u) {
        sim_printf ("  TLSB node %u: KN8AE EV5/EV56 CPU module (%u MHz, 4 MB B-cache)\r\n",
                    n, m->mhz);
        }
    else if (dtype == 0x5000u) {
        t_uint64 mb = turbolaser_tlsb_node_mem_bytes (n) >> 20;
        ms7cc_total += mb;
        sim_printf ("  TLSB node %u: MS7CC ECC DRAM %llu MB OK\r\n",
                    n, (unsigned long long) mb);
        }
    else if (dtype == 0x2020u) {
        sim_printf ("  TLSB node %u: KFTIA Integrated I/O Adapter (DWLPB Hose 0)\r\n", n);
        }
    }
sim_printf ("  Total system memory: %llu MB\r\n\r\n",
            (unsigned long long) (ms7cc_total ? ms7cc_total : (t_uint64) total_mb));
print_palcode_summary ();
snprintf (title, sizeof (title), "DEC AlphaServer %s (TurboLaser) -- OpenSRM V1.0",
          is_8200 ? "8200" : "8400");
print_bsd_box (title, FALSE);

turbolaser_banner_probe_hose (0u);

sim_printf ("\r\nprobing pka0.7.0.1.0 (ISP1020 SCSI bus 0)\r\n");
if (!print_attached_units ("DKA", "dka", "0.1.0", FALSE, NULL))
    sim_printf ("  (no SCSI devices attached)\r\n");
if (dev_is_enabled ("TZ"))
    (void) print_attached_units ("TZ", "mka", "0.1.0", TRUE, NULL);
if (dev_is_enabled ("SYM")) {
    uint32 sb = 0u, sd = 3u;
    char sbuf[48];
    sym_get_slot (&sb, &sd);
    snprintf (sbuf, sizeof (sbuf), "0.%u.%u", sd, sb);
    (void) print_h1_attached_units ("SYM", "dkb", "DKB", sbuf);
    if (dev_is_enabled ("SYMT"))
        (void) print_attached_units ("SYMT", "mkb", sbuf, TRUE, NULL);
    }
if (dev_is_enabled ("TU")) {
    has_mac = alpha_tulip_get_mac (mac);
    sim_printf ("\r\nprobing ewa0.0.0.2.0 (DEC 21143 DE500)\r\n");
    if (has_mac)
        sim_printf ("  MAC address: %02X-%02X-%02X-%02X-%02X-%02X  |  Mode: Auto-Negotiate (100BaseTX-FD)\r\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    else
        sim_printf ("  (not attached)\r\n");
    }
sim_printf ("\r\n");
print_smp_bringup ();
bootdev = first_attached_bootdev ("DKA", "dka", "0.1.0");
print_srm_env (bootdev, "serial", srm_os_type ());
}

#else /* MIATA */
if (alpha_miata_is_arc ()) {
    snprintf (title, sizeof (title), "simh-ng AlphaBIOS V1.0 (%s / Miata HLE)", m->name);
    print_bsd_box (title, TRUE);
    sim_printf ("Initializing PYXIS core logic (21174)...\r\n");
    sim_printf ("  CPU:  %s  CPU0 @ %u MHz\r\n", m->name, m->mhz);
    sim_printf ("  MEM:  %u MB ECC DIMM (Array 0: %u MB OK | Array 1: %u MB OK)\r\n\r\n",
                total_mb, total_mb / 2u, total_mb - (total_mb / 2u));
    sim_printf ("Loading clean-room Windows NT PALcode (HLE)...\r\n");
    sim_printf ("  NT PALcode installed at 0x0000000000010000\r\n");
    sim_printf ("  ARC System Table / Configuration Tree constructed\r\n\r\n");
    sim_printf ("Probing PCI Bus 0 / Bus 1...\r\n");
    if (dev_is_enabled ("TU")) {
        has_mac = alpha_tulip_get_mac (mac);
        if (has_mac)
            sim_printf ("  bus 0, slot 3  - DECchip 21143 Ethernet (%02X-%02X-%02X-%02X-%02X-%02X)\r\n",
                        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        else
            sim_printf ("  bus 0, slot 3  - DECchip 21143 Ethernet\r\n");
        }
    sim_printf ("  bus 0, slot 7  - Cypress CY82C693 PCI-ISA/IDE Bridge\r\n");
    if (dev_is_enabled ("MSER"))
        sim_printf ("  bus 0, slot 9  - Oxford OX16PCI954 4-Port Serial (mser0)\r\n");
    if (dev_is_enabled ("VGA") && alpha_vga_enabled ())
        sim_printf ("  bus 0, slot 11 - %s\r\n", alpha_vga_model_desc ());
    if (dev_is_enabled ("DIGI"))
        sim_printf ("  bus 0, slot 12 - DigiBoard FEP5 8-Port Serial (digi0)\r\n");
    sim_printf ("  bus 1, slot 8  - QLogic ISP1020/1040 SCSI (scsi(0))\r\n\r\n");
    sim_printf ("Probing IDE / SCSI devices...\r\n");
    (void) print_attached_units ("IDE", "dqa", "0.7.0", FALSE, "multi");
    if (!print_attached_units ("DKA", "dka", "0.1008.0", FALSE, "scsi"))
        sim_printf ("  (no SCSI devices attached)\r\n");
    sim_printf ("\r\n");
    }
else {
    sim_printf ("simh-ng %s  (Miata HLE)\r\n", m->desc);
    sim_printf ("Clean-Room SROM/SRM V1.0  --  %s  CPU0 @ %u MHz\r\n\r\n", m->name, m->mhz);
    sim_printf ("Initializing PYXIS core logic...\r\n");
    sim_printf ("  PYXIS rev 2  |  21174 System Controller  |  PCI Hose 0\r\n");
    print_memory_arrays (total_mb, "ECC DIMM", 2u);
    print_palcode_summary ();
    snprintf (title, sizeof (title), "simh-ng OpenSRM Console V1.0 (%s / Miata HLE)", m->name);
    print_bsd_box (title, FALSE);
    sim_printf ("probing Hose 0, PCI\r\n");
    if (dev_is_enabled ("TU"))
        sim_printf ("  bus 0, slot 3  - DECchip 21143 Ethernet (ewa0.0.0.3.0)\r\n");
    sim_printf ("  bus 0, slot 7  - Cypress CY82C693 PCI-ISA/IDE Bridge (pqa0.0.0.7.0)\r\n");
    if (dev_is_enabled ("MSER"))
        sim_printf ("  bus 0, slot 9  - Oxford OX16PCI954 4-Port Serial (mser0)\r\n");
    if (dev_is_enabled ("VGA")) {
        sim_printf ("  bus 0, slot 11 - %s (vga0.0.0.11.0)\r\n", alpha_vga_model_desc ());
        gfx = alpha_vga_is_graphics_console ();
        }
    if (dev_is_enabled ("DIGI"))
        sim_printf ("  bus 0, slot 12 - DigiBoard FEP5 8-Port Serial (digi0)\r\n");
    sim_printf ("  bus 1, slot 8  - QLogic ISP1020/1040 SCSI (pka0.7.0.1008.0)\r\n");
    if (dev_is_enabled ("IDE")) {
        sim_printf ("\r\nprobing pqa0.0.0.7.0 (IDE bus 0)\r\n");
        if (!print_attached_units ("IDE", "dqa", "0.7.0", FALSE, NULL))
            sim_printf ("  (no IDE devices attached)\r\n");
        }
    sim_printf ("\r\nprobing pka0.7.0.1008.0 (SCSI bus 0)\r\n");
    if (!print_attached_units ("DKA", "dka", "0.1008.0", FALSE, NULL))
        sim_printf ("  (no SCSI devices attached)\r\n");
    if (dev_is_enabled ("TU")) {
        has_mac = alpha_tulip_get_mac (mac);
        sim_printf ("\r\nprobing ewa0.0.0.3.0 (DEC 21143)\r\n");
        if (has_mac)
            sim_printf ("  MAC address: %02X-%02X-%02X-%02X-%02X-%02X  |  Mode: Auto-Negotiate (100BaseTX-FD)\r\n",
                        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        else
            sim_printf ("  (not attached)\r\n");
        }
    sim_printf ("\r\n");
    print_smp_bringup ();
    bootdev = first_attached_bootdev ("DKA", "dka", "0.1008.0");
    if (bootdev == NULL)
        bootdev = first_attached_bootdev ("IDE", "dqa", "0.7.0");
    print_srm_env (bootdev, gfx ? "graphics" : "serial", srm_os_type ());
    }
#endif
fflush (stdout);
}

void alpha_banner_maybe_print (void)
{
if (banner_printed)
    return;
/* Print on cold firmware entry (PAL mode at SRM/ROM base). */
#ifdef ALPHA_TURBOLASER
if (pal_mode != 0u && ((PC >= 0x10000ULL && PC < 0x40000ULL) || PC >= 0x400000ULL)) {
#else
if (pal_mode != 0u && (PC == 0x10000ULL || PC >= 0x400000ULL)) {
#endif
    banner_printed = TRUE;
    alpha_banner_print ();
    }
}
