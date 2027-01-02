/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_sys.c: SIMH system interface for the clean-room x86 PC/AT simulator.
 */

#include "x86_defs.h"
#include <stdio.h>
#include <stdlib.h>

char sim_name[] = "x86 (Dual Pentium Pro 200)";

DEVICE *sim_devices[] = {
    &cpu_dev,
    &rom_dev,
    &ide_dev,
    &fd_dev,
    &ne_dev,
    &rl_dev,
    &mser_dev,
    &sym_dev,
    &symt_dev,
    &tti_dev,
    &vga_dev,
    &sb16_dev,
    &hostfs_dev,
    NULL
};

int32 sim_emax = 16;

const char *sim_stop_messages[SCPE_BASE] = {
    "Unknown error",
    "HLT instruction",
    "Breakpoint",
    "Unimplemented/invalid opcode",
    "Memory error",
    "ACPI S5 soft power-off"
};

t_stat sim_load (FILE *fileref, CONST char *cptr, CONST char *fnam, int flag)
{
    if (flag != 0)
        return SCPE_NOFNC;
    t_stat r = x86_chipset_init ();
    if (r != SCPE_OK)
        return r;
    uint32 addr = 0;
    if (cptr && *cptr)
        addr = (uint32)strtoul (cptr, NULL, 16);
    int ch;
    while ((ch = fgetc (fileref)) != EOF) {
        if (addr >= x86_sys.mem_size)
            return SCPE_MEM;
        x86_sys.mem[addr++] = (uint8)ch;
    }
    return SCPE_OK;
}

t_stat fprint_sym (FILE *of, t_addr addr, t_value *val, UNIT *uptr, int32 sw)
{
    (void)addr;
    (void)uptr;
    (void)sw;
    fprintf (of, "%02X", (unsigned)(val[0] & 0xFFu));
    return SCPE_OK;
}

t_stat parse_sym (CONST char *cptr, t_addr addr, UNIT *uptr, t_value *val, int32 sw)
{
    (void)addr;
    (void)uptr;
    (void)sw;
    t_stat r;
    val[0] = get_uint (cptr, 16, 0xFF, &r);
    return r;
}
