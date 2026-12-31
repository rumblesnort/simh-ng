/* mips_tc.c: TURBOchannel bus manager, Extender, PMAZC-AA, and PMAD-BA (DECaudio)

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   Except as contained in this notice, the name of the authors shall not be
   used in advertising or otherwise to promote the sale, use or other dealings
   in this Software without prior written authorization from the authors.

   Clean-room implementation based on:
   - [TCFW]     DEC TURBOchannel Firmware Specification (EK-TCFW-OM-001).
   - [TCHW]     DEC TURBOchannel Hardware Specification (EK-TCHW-OM-001).
   - [NCR53C94] NCR 53C94/53C96 Advanced SCSI Controller Data Sheet (PMAZC-AA).
   - [AM79C30]  AMD Am79C30A Digital Subscriber Controller Data Sheet (PMAD-BA).
   - [NETBSD]   NetBSD sys/dev/tc/tc.c, tcds.c, bba.c (cross-check only).
*/

#include "mips_defs.h"
#include "kn05/kn05_defs.h"

#define TC_OPT_NONE     0
#define TC_OPT_FB       1
#define TC_OPT_PMAZC    2   /* PMAZC-AA dual-channel Fast SCSI */
#define TC_OPT_PMAD_BA  3   /* PMAD-BA / LoFi DECaudio */
#define TC_OPT_EXTENDER 4   /* TURBOchannel Extender */
#define TC_OPT_PMAD_AA  5   /* PMAD-AA TURBOchannel Ethernet */
#define TC_OPT_PMAZ_AA  6   /* PMAZ-AA TURBOchannel SCSI-2 */
#define TC_OPT_PMAG_DV  7   /* PMAG-DV MAXINE on-board xcfb0 */

#define TC_NUM_SLOTS    3

static uint32 tc_slot_opt[TC_NUM_SLOTS] = { TC_OPT_NONE, TC_OPT_NONE, TC_OPT_NONE };
static uint32 tc_pmazc_csr[TC_NUM_SLOTS] = { 0, 0, 0 };
static uint32 tc_audio_reg[TC_NUM_SLOTS][8];

extern uint32 mips_tc_fb_read(uint32 slot_off, uint32 width);
extern void mips_tc_fb_write(uint32 slot_off, uint32 width, uint32 data);
extern uint32 mips_tc_lance_read(uint32 slot, uint32 off, uint32 width);
extern void mips_tc_lance_write(uint32 slot, uint32 off, uint32 width, uint32 data);
extern uint32 mips_tc_asc_read(uint32 slot, uint32 off, uint32 width);
extern void mips_tc_asc_write(uint32 slot, uint32 off, uint32 width, uint32 data);
extern DEVICE fb_dev;
extern DEVICE ln1_dev;
extern DEVICE rzb_dev;
#if defined(MIPS_MACH_MAXINE)
extern DEVICE xcfb_dev;
#endif

static t_stat tc_reset(DEVICE *dptr);
static t_stat tc_set_opt(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat tc_show_opt(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT tc_unit[TC_NUM_SLOTS] = {
    { UDATA(NULL, 0, 0) },
    { UDATA(NULL, 0, 0) },
    { UDATA(NULL, 0, 0) }
};

static const char *tc_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    return "DEC TURBOchannel Bus (12.5 MHz), Slots 0-2, PA 0x10000000-0x1BFFFFFF";
#else
    return "DEC TURBOchannel Bus & Extender (25 MHz), Slots 0-2, PA 0x1E000000-0x1F7FFFFF";
#endif
}

static MTAB tc_mod[] = {
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    { MTAB_XTD | MTAB_VDV, 0, "DEC TURBOchannel Bus (12.5 MHz), Slots 0-2, PA 0x10000000-0x1BFFFFFF", NULL, NULL, NULL, NULL, "Display TURBOchannel bus" },
#else
    { MTAB_XTD | MTAB_VDV, 0, "DEC TURBOchannel Bus & Extender (25 MHz), Slots 0-2, PA 0x1E000000-0x1F7FFFFF", NULL, NULL, NULL, NULL, "Display TURBOchannel bus" },
#endif
    { MTAB_XTD | MTAB_VUN, TC_OPT_NONE,     NULL, "NONE",     &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, TC_OPT_FB,       NULL, "FB",       &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, TC_OPT_PMAZC,    NULL, "PMAZC-AA", &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, TC_OPT_PMAD_BA,  NULL, "PMAD-BA",  &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, TC_OPT_PMAD_AA,  NULL, "PMAD-AA",  &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, TC_OPT_PMAZ_AA,  NULL, "PMAZ-AA",  &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, TC_OPT_EXTENDER, NULL, "EXTENDER", &tc_set_opt, NULL, NULL },
    { MTAB_XTD | MTAB_VUN, 0, "OPTION", NULL, NULL, &tc_show_opt, NULL },
    { 0 }
};

static DEBTAB tc_debug[] = {
    { "REG", 0x0001, "TURBOchannel slot accesses" },
    { 0 }
};

DEVICE tc_dev = {
    "TC", tc_unit, NULL, tc_mod,
    TC_NUM_SLOTS, 16, 24, 1, 16, 8,
    NULL, NULL, &tc_reset,
    NULL, NULL, NULL,
    NULL, DEV_DEBUG, 0, tc_debug,
    NULL, NULL, NULL, NULL, NULL, &tc_description
};

static uint32 tc_rom_read(const char *name, uint32 off)
{
    uint32 roff = off & 0x3FFFFu;
    uint32 idx = (roff >> 2) & 0x3FFu;
    if (idx == 0x3E0 / 4) return 0x01; /* width = 1 */
    if (idx == 0x3E4 / 4) return 0x04; /* stride = 4 */
    if (idx == 0x3E8 / 4) return 0x01; /* rom_size = 1 * 8KB */
    if (idx == 0x3EC / 4) return 0x02; /* slot_size = 8MB */
    if (idx == 0x3F0 / 4) return 0x55;
    if (idx == 0x3F4 / 4) return 0x00;
    if (idx == 0x3F8 / 4) return 0xAA;
    if (idx == 0x3FC / 4) return 0xFF;
    if (idx >= 0x400 / 4 && idx < 0x420 / 4)
        return (uint32)(uint8)"V1.0    "[idx - (0x400 / 4)];
    if (idx >= 0x420 / 4 && idx < 0x440 / 4)
        return (uint32)(uint8)"DEC     "[idx - (0x420 / 4)];
    if (idx >= 0x440 / 4 && idx < 0x460 / 4)
        return (uint32)(uint8)name[idx - (0x440 / 4)];
    if (idx >= 0x460 / 4 && idx < 0x470 / 4)
        return (uint32)(uint8)"TCF0"[idx - (0x460 / 4)];
    return 0;
}

t_bool mips_tc_read(uint32 slot, uint32 off, uint32 width, uint32 *val)
{
    uint32 opt;
    if (slot >= TC_NUM_SLOTS)
        return FALSE;
    opt = tc_slot_opt[slot];
    if (opt == TC_OPT_NONE && slot == 0 && !(fb_dev.flags & DEV_DIS))
        opt = TC_OPT_FB;
    if (opt == TC_OPT_NONE && slot == 1 && !(ln1_dev.flags & DEV_DIS))
        opt = TC_OPT_PMAD_AA;
    if (opt == TC_OPT_NONE && slot == 2 && !(rzb_dev.flags & DEV_DIS))
        opt = TC_OPT_PMAZ_AA;
#if defined(MIPS_MACH_MAXINE)
    if (opt == TC_OPT_NONE && slot == 2 && !(xcfb_dev.flags & DEV_DIS))
        opt = TC_OPT_PMAG_DV;
#endif

    switch (opt) {
    case TC_OPT_FB:
        *val = mips_tc_fb_read(off, width);
        return TRUE;
    case TC_OPT_PMAZC:
        if (off < 0x040000u || (off >= 0x3C0000u && off < 0x400000u))
            *val = tc_rom_read("PMAZC-AA", off);
        else if (off >= 0x100000u && off < 0x100010u)
            *val = tc_pmazc_csr[slot];
        else
            *val = 0;
        return TRUE;
    case TC_OPT_PMAD_BA:
        if (off < 0x040000u || (off >= 0x3C0000u && off < 0x400000u))
            *val = tc_rom_read("PMAD-BA ", off);
        else if (off >= 0x080000u && off < 0x080020u)
            *val = tc_audio_reg[slot][(off >> 2) & 0x7u];
        else
            *val = 0;
        return TRUE;
    case TC_OPT_EXTENDER:
        if (off < 0x040000u || (off >= 0x3C0000u && off < 0x400000u))
            *val = tc_rom_read("TC-EXT  ", off);
        else
            *val = 0;
        return TRUE;
    case TC_OPT_PMAD_AA:
        *val = mips_tc_lance_read(slot, off, width);
        return TRUE;
    case TC_OPT_PMAZ_AA:
        *val = mips_tc_asc_read(slot, off, width);
        return TRUE;
    case TC_OPT_PMAG_DV:
        if (off < 0x040000u || (off >= 0x3C0000u && off < 0x400000u))
            *val = tc_rom_read("PMAG-DV ", off);
        else
            *val = 0;
        return TRUE;
    default:
        return FALSE;
    }
}

t_bool mips_tc_write(uint32 slot, uint32 off, uint32 width, uint32 data)
{
    uint32 opt;
    if (slot >= TC_NUM_SLOTS)
        return FALSE;
    opt = tc_slot_opt[slot];
    if (opt == TC_OPT_NONE && slot == 0 && !(fb_dev.flags & DEV_DIS))
        opt = TC_OPT_FB;
    if (opt == TC_OPT_NONE && slot == 1 && !(ln1_dev.flags & DEV_DIS))
        opt = TC_OPT_PMAD_AA;
    if (opt == TC_OPT_NONE && slot == 2 && !(rzb_dev.flags & DEV_DIS))
        opt = TC_OPT_PMAZ_AA;
#if defined(MIPS_MACH_MAXINE)
    if (opt == TC_OPT_NONE && slot == 2 && !(xcfb_dev.flags & DEV_DIS))
        opt = TC_OPT_PMAG_DV;
#endif

    switch (opt) {
    case TC_OPT_FB:
        mips_tc_fb_write(off, width, data);
        return TRUE;
    case TC_OPT_PMAZC:
        if (off >= 0x100000u && off < 0x100010u)
            tc_pmazc_csr[slot] = data;
        return TRUE;
    case TC_OPT_PMAD_BA:
        if (off >= 0x080000u && off < 0x080020u)
            tc_audio_reg[slot][(off >> 2) & 0x7u] = data;
        return TRUE;
    case TC_OPT_EXTENDER:
        return TRUE;
    case TC_OPT_PMAD_AA:
        mips_tc_lance_write(slot, off, width, data);
        return TRUE;
    case TC_OPT_PMAZ_AA:
        mips_tc_asc_write(slot, off, width, data);
        return TRUE;
    case TC_OPT_PMAG_DV:
        return TRUE;
    default:
        return FALSE;
    }
}

static t_stat tc_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    for (i = 0; i < TC_NUM_SLOTS; i++) {
        tc_pmazc_csr[i] = 0;
        memset(tc_audio_reg[i], 0, sizeof(tc_audio_reg[i]));
    }
    return SCPE_OK;
}

static t_stat tc_set_opt(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 slot = (uint32)(uptr - tc_unit);
    (void)cptr; (void)desc;
    if (slot < TC_NUM_SLOTS)
        tc_slot_opt[slot] = (uint32)val;
    return SCPE_OK;
}

static t_stat tc_show_opt(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 slot = (uint32)(uptr - tc_unit);
    const char *names[] = { "NONE", "FB", "PMAZC-AA", "PMAD-BA", "EXTENDER", "PMAD-AA", "PMAZ-AA" };
    (void)val; (void)desc;
    if (slot < TC_NUM_SLOTS && tc_slot_opt[slot] < 7)
        fprintf(st, "%s", names[tc_slot_opt[slot]]);
    return SCPE_OK;
}
