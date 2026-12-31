/* sparc_sys.c: SIMH system interface, ELF32/ELF64 loader, and SPARC v9 disassembler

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
     [SPARCV9] The SPARC Architecture Manual, Version 9
*/

#include "sparc_defs.h"
#include <stdio.h>
#include <string.h>

REG *sim_PC = &cpu_reg[0];
int32 sim_emax = 1;

const char *sim_stop_messages[SCPE_BASE] = {
    "Unknown error",
    "HALT",
    "Breakpoint",
    "Unimplemented instruction",
    "RED state exception",
    "Machine check"
};

static const char *reg_names[32] = {
    "%g0", "%g1", "%g2", "%g3", "%g4", "%g5", "%g6", "%g7",
    "%o0", "%o1", "%o2", "%o3", "%o4", "%o5", "%sp", "%o7",
    "%l0", "%l1", "%l2", "%l3", "%l4", "%l5", "%l6", "%l7",
    "%i0", "%i1", "%i2", "%i3", "%i4", "%i5", "%fp", "%i7"
};

t_bool build_dev_tab(void)
{
    return SCPE_OK;
}

static uint16 rd_be16(const uint8 *p)
{
    return (uint16)(((uint16)p[0] << 8) | p[1]);
}

static uint32 rd_be32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}

static t_uint64 rd_be64(const uint8 *p)
{
    return ((t_uint64)rd_be32(p) << 32) | rd_be32(p + 4);
}

static t_stat load_elf(FILE *fileref)
{
    uint8 ehdr[64];
    uint8 ei_class;
    t_uint64 entry, phoff;
    uint16 phnum, phentsize, i;

    if (fseek(fileref, 0, SEEK_SET) != 0 || fread(ehdr, 1, 64, fileref) < 52)
        return SCPE_IOERR;
    if (ehdr[0] != 0x7F || ehdr[1] != 'E' || ehdr[2] != 'L' || ehdr[3] != 'F' || ehdr[5] != 2)
        return SCPE_FMT;

    ei_class = ehdr[4];
    if (ei_class == 1) {
        entry = rd_be32(ehdr + 24);
        phoff = rd_be32(ehdr + 28);
        phentsize = rd_be16(ehdr + 42);
        phnum = rd_be16(ehdr + 44);
    } else if (ei_class == 2) {
        entry = rd_be64(ehdr + 24);
        phoff = rd_be64(ehdr + 32);
        phentsize = rd_be16(ehdr + 54);
        phnum = rd_be16(ehdr + 56);
    } else {
        return SCPE_FMT;
    }

    for (i = 0; i < phnum; i++) {
        uint8 ph[56];
        uint32 p_type;
        t_uint64 p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, dst, j;
        if (fseek(fileref, (long)(phoff + (t_uint64)i * phentsize), SEEK_SET) != 0)
            return SCPE_IOERR;
        if (fread(ph, 1, (ei_class == 2) ? 56 : 32, fileref) != ((ei_class == 2) ? 56u : 32u))
            return SCPE_IOERR;
        p_type = rd_be32(ph);
        if (p_type != 1)
            continue;
        if (ei_class == 1) {
            p_offset = rd_be32(ph + 4);
            p_vaddr  = rd_be32(ph + 8);
            p_paddr  = rd_be32(ph + 12);
            p_filesz = rd_be32(ph + 16);
            p_memsz  = rd_be32(ph + 20);
        } else {
            p_offset = rd_be64(ph + 8);
            p_vaddr  = rd_be64(ph + 16);
            p_paddr  = rd_be64(ph + 24);
            p_filesz = rd_be64(ph + 32);
            p_memsz  = rd_be64(ph + 40);
        }
        dst = (p_paddr != 0) ? p_paddr : p_vaddr;
        if (fseek(fileref, (long)p_offset, SEEK_SET) != 0)
            return SCPE_IOERR;
        for (j = 0; j < p_filesz; j++) {
            int c = fgetc(fileref);
            if (c == EOF) return SCPE_IOERR;
            sparc_phys_write(dst + j, 1, (uint8)c);
        }
        for (; j < p_memsz; j++)
            sparc_phys_write(dst + j, 1, 0);
    }

    sparc_cpu.pc = entry;
    sparc_cpu.npc = entry + 4;
    return SCPE_OK;
}

t_stat sim_load(FILE *fileref, CONST char *cptr, CONST char *fnam, int flag)
{
    uint8 magic[4];
    if (flag != 0)
        return SCPE_NOFNC;
    if (fread(magic, 1, 4, fileref) != 4)
        return SCPE_IOERR;
    if (magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F')
        return load_elf(fileref);

    /* Raw binary load at 0x1FFF0000000ULL (PROM) or 0x0 (RAM) */
    {
        t_uint64 base = 0;
        t_uint64 off = 0;
        int c;
        if (cptr && *cptr)
            base = (t_uint64)strtoull(cptr, NULL, 16);
        fseek(fileref, 0, SEEK_SET);
        while ((c = fgetc(fileref)) != EOF) {
            sparc_phys_write(base + off, 1, (uint8)c);
            off++;
        }
        return SCPE_OK;
    }
}

t_stat fprint_sym(FILE *of, t_addr addr, t_value *val, UNIT *uptr, int32 sw)
{
    uint32 insn = (uint32)val[0];
    uint32 op = SPARC_OP(insn);
    (void)addr; (void)uptr; (void)sw;

    if (op == 1) {
        fprintf(of, "call 0x%llx", (unsigned long long)(addr + ((t_int64)(int32)(insn << 2))));
        return SCPE_OK;
    }
    if (op == 0) {
        uint32 op2 = SPARC_OP2(insn);
        uint32 rd = SPARC_RD(insn);
        if (op2 == 4) {
            if (rd == 0 && (insn & 0x3FFFFFu) == 0) fprintf(of, "nop");
            else fprintf(of, "sethi 0x%x, %s", insn & 0x3FFFFFu, reg_names[rd]);
            return SCPE_OK;
        }
        fprintf(of, "br/op2=%u 0x%08x", op2, insn);
        return SCPE_OK;
    }
    if (op == 2) {
        uint32 op3 = SPARC_OP3(insn);
        fprintf(of, "alu op3=0x%02x %s, %s", op3, reg_names[SPARC_RS1(insn)], reg_names[SPARC_RD(insn)]);
        return SCPE_OK;
    }
    fprintf(of, "mem op3=0x%02x %s, %s", SPARC_OP3(insn), reg_names[SPARC_RS1(insn)], reg_names[SPARC_RD(insn)]);
    return SCPE_OK;
}

t_stat parse_sym(CONST char *cptr, t_addr addr, UNIT *uptr, t_value *val, int32 sw)
{
    (void)cptr; (void)addr; (void)uptr; (void)val; (void)sw;
    return SCPE_ARG;
}
