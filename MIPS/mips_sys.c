/* mips_sys.c: SIMH system interface, ELF loader, and MIPS-III disassembler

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
     [R4400UM] MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich, 1994)
*/

#include "mips_defs.h"
#include <ctype.h>

REG *sim_PC = &cpu_reg[0];
int32 sim_emax = 1;

const char *sim_stop_messages[SCPE_BASE] = {
    "Unknown error",
    "HALT",
    "Breakpoint",
    "Unimplemented instruction",
    "Machine check"
};

static const char *gpr_names[32] = {
    "$zero", "$at", "$v0", "$v1", "$a0", "$a1", "$a2", "$a3",
    "$t0",   "$t1", "$t2", "$t3", "$t4", "$t5", "$t6", "$t7",
    "$s0",   "$s1", "$s2", "$s3", "$s4", "$s5", "$s6", "$s7",
    "$t8",   "$t9", "$k0", "$k1", "$gp", "$sp", "$fp", "$ra"
};

t_bool build_dev_tab(void)
{
    return SCPE_OK;
}

static t_uint64 va_to_pa_load(t_uint64 addr)
{
    if (addr >= 0x80000000ULL && addr <= 0xBFFFFFFFULL)
        return addr & 0x1FFFFFFFULL;
    if (addr >= 0xFFFFFFFF80000000ULL && addr <= 0xFFFFFFFFBFFFFFFFULL)
        return addr & 0x1FFFFFFFULL;
    return addr & 0x1FFFFFFFULL;
}

t_stat sim_load(FILE *fileref, CONST char *cptr, CONST char *fnam, int flag)
{
    uint8 hdr[64];
    size_t n;

    if (flag != 0)
        return SCPE_NOFNC;

    n = fread(hdr, 1, sizeof(hdr), fileref);
    if (n < 4)
        return SCPE_FMT;

    /* ELF32 little-endian or big-endian MIPS */
    if (hdr[0] == 0x7Fu && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F' &&
        hdr[4] == 1 && (hdr[5] == 1 || hdr[5] == 2)) {
        t_bool be = (hdr[5] == 2);
        uint32 e_entry = be ? (((uint32)hdr[24] << 24) | ((uint32)hdr[25] << 16) | ((uint32)hdr[26] << 8) | hdr[27])
                            : *(uint32 *)(hdr + 24);
        uint32 e_phoff = be ? (((uint32)hdr[28] << 24) | ((uint32)hdr[29] << 16) | ((uint32)hdr[30] << 8) | hdr[31])
                            : *(uint32 *)(hdr + 28);
        uint16 e_phentsize = be ? (uint16)(((uint16)hdr[42] << 8) | hdr[43]) : *(uint16 *)(hdr + 42);
        uint16 e_phnum = be ? (uint16)(((uint16)hdr[44] << 8) | hdr[45]) : *(uint16 *)(hdr + 44);
        uint16 i;

        for (i = 0; i < e_phnum; i++) {
            uint8 ph[32];
            fseek(fileref, (long)(e_phoff + (uint32)i * e_phentsize), SEEK_SET);
            if (fread(ph, 1, 32, fileref) != 32)
                return SCPE_IOERR;
            uint32 p_type = be ? (((uint32)ph[0] << 24) | ((uint32)ph[1] << 16) | ((uint32)ph[2] << 8) | ph[3])
                               : *(uint32 *)(ph + 0);
            uint32 p_offset = be ? (((uint32)ph[4] << 24) | ((uint32)ph[5] << 16) | ((uint32)ph[6] << 8) | ph[7])
                                 : *(uint32 *)(ph + 4);
            uint32 p_vaddr = be ? (((uint32)ph[8] << 24) | ((uint32)ph[9] << 16) | ((uint32)ph[10] << 8) | ph[11])
                                : *(uint32 *)(ph + 8);
            uint32 p_paddr = be ? (((uint32)ph[12] << 24) | ((uint32)ph[13] << 16) | ((uint32)ph[14] << 8) | ph[15])
                                : *(uint32 *)(ph + 12);
            uint32 p_filesz = be ? (((uint32)ph[16] << 24) | ((uint32)ph[17] << 16) | ((uint32)ph[18] << 8) | ph[19])
                                 : *(uint32 *)(ph + 16);
            if (p_type != 1 || p_filesz == 0)
                continue;
            t_uint64 pa = va_to_pa_load(p_paddr ? p_paddr : p_vaddr);
            fseek(fileref, (long)p_offset, SEEK_SET);
            for (uint32 j = 0; j < p_filesz; j++) {
                int ch = fgetc(fileref);
                if (ch == EOF) return SCPE_IOERR;
                mips_phys_write_debug(pa + j, 1, (uint8)ch);
            }
        }
        mips_cpu[0].pc = SEXT32(e_entry);
        return SCPE_OK;
    }

    /* Big-endian ECOFF MIPS (0x0160 / 0x0163) */
    {
        uint16 ecoff_magic = (uint16)(((uint16)hdr[0] << 8) | hdr[1]);
        uint16 nscns = (uint16)(((uint16)hdr[2] << 8) | hdr[3]);
        uint16 opthdr = (uint16)(((uint16)hdr[16] << 8) | hdr[17]);
        if ((ecoff_magic == 0x0160u || ecoff_magic == 0x0163u) && opthdr >= 56u && n >= 56u) {
            uint32 entry = ((uint32)hdr[36] << 24) | ((uint32)hdr[37] << 16) |
                           ((uint32)hdr[38] << 8) | hdr[39];
            uint16 i;
            for (i = 0; i < nscns; i++) {
                uint8 sh[40];
                fseek(fileref, (long)(20u + opthdr + (uint32)i * 40u), SEEK_SET);
                if (fread(sh, 1, 40, fileref) != 40)
                    return SCPE_IOERR;
                uint32 s_vaddr = ((uint32)sh[12] << 24) | ((uint32)sh[13] << 16) |
                                 ((uint32)sh[14] << 8) | sh[15];
                uint32 s_size = ((uint32)sh[16] << 24) | ((uint32)sh[17] << 16) |
                                ((uint32)sh[18] << 8) | sh[19];
                uint32 s_scnptr = ((uint32)sh[20] << 24) | ((uint32)sh[21] << 16) |
                                  ((uint32)sh[22] << 8) | sh[23];
                if (s_size == 0u)
                    continue;
                t_uint64 pa = va_to_pa_load(s_vaddr);
                if (s_scnptr != 0u) {
                    fseek(fileref, (long)s_scnptr, SEEK_SET);
                    for (uint32 j = 0; j < s_size; j++) {
                        int ch = fgetc(fileref);
                        if (ch == EOF) return SCPE_IOERR;
                        mips_phys_write_debug(pa + j, 1, (uint8)ch);
                    }
                } else {
                    for (uint32 j = 0; j < s_size; j++)
                        mips_phys_write_debug(pa + j, 1, 0);
                }
            }
            mips_cpu[0].pc = SEXT32(entry);
            return SCPE_OK;
        }
    }

    /* Raw binary: -R loads to PROM (0x1FC00000), -O <hex> loads to origin */
    {
        t_uint64 origin = 0;
        if (sim_switches & SWMASK('R')) {
            origin = 0x1FC00000ULL;
        } else if (cptr && *cptr) {
            t_uint64 v = 0;
            if (sscanf(cptr, "%llx", (unsigned long long *)&v) == 1)
                origin = va_to_pa_load(v);
        }
        fseek(fileref, 0, SEEK_SET);
        int ch;
        t_uint64 off = 0;
        while ((ch = fgetc(fileref)) != EOF) {
            mips_phys_write_debug(origin + off, 1, (uint8)ch);
            off++;
        }
        return SCPE_OK;
    }
}

t_stat fprint_sym(FILE *of, t_addr addr, t_value *val, UNIT *uptr, int32 sw)
{
    uint32 inst = (uint32)(val[0] & 0xFFFFFFFFu);
    uint32 op = MIPS_OP(inst);
    uint32 rs = MIPS_RS(inst);
    uint32 rt = MIPS_RT(inst);
    uint32 rd = MIPS_RD(inst);
    uint32 sa = MIPS_SA(inst);
    uint32 fn = MIPS_FN(inst);
    int32 simm = MIPS_SIMM(inst);

    if (!(sw & SWMASK('M')))
        return SCPE_ARG;

    if (inst == 0) {
        fprintf(of, "nop");
        return SCPE_OK;
    }

    switch (op) {
    case 0x00:
        switch (fn) {
        case 0x00: fprintf(of, "sll %s, %s, %u", gpr_names[rd], gpr_names[rt], sa); break;
        case 0x02: fprintf(of, "srl %s, %s, %u", gpr_names[rd], gpr_names[rt], sa); break;
        case 0x03: fprintf(of, "sra %s, %s, %u", gpr_names[rd], gpr_names[rt], sa); break;
        case 0x08: fprintf(of, "jr %s", gpr_names[rs]); break;
        case 0x09: fprintf(of, "jalr %s, %s", gpr_names[rd], gpr_names[rs]); break;
        case 0x0C: fprintf(of, "syscall"); break;
        case 0x0D: fprintf(of, "break 0x%x", (inst >> 6) & 0xFFFFFu); break;
        case 0x20: fprintf(of, "add %s, %s, %s", gpr_names[rd], gpr_names[rs], gpr_names[rt]); break;
        case 0x21: fprintf(of, "addu %s, %s, %s", gpr_names[rd], gpr_names[rs], gpr_names[rt]); break;
        case 0x23: fprintf(of, "subu %s, %s, %s", gpr_names[rd], gpr_names[rs], gpr_names[rt]); break;
        case 0x24: fprintf(of, "and %s, %s, %s", gpr_names[rd], gpr_names[rs], gpr_names[rt]); break;
        case 0x25: fprintf(of, "or %s, %s, %s", gpr_names[rd], gpr_names[rs], gpr_names[rt]); break;
        case 0x2A: fprintf(of, "slt %s, %s, %s", gpr_names[rd], gpr_names[rs], gpr_names[rt]); break;
        default:   fprintf(of, "special 0x%02x", fn); break;
        }
        return SCPE_OK;
    case 0x02: fprintf(of, "j 0x%08llx", (unsigned long long)(((addr + 4) & 0xF0000000ULL) | ((t_uint64)MIPS_TARGET(inst) << 2))); return SCPE_OK;
    case 0x03: fprintf(of, "jal 0x%08llx", (unsigned long long)(((addr + 4) & 0xF0000000ULL) | ((t_uint64)MIPS_TARGET(inst) << 2))); return SCPE_OK;
    case 0x04: fprintf(of, "beq %s, %s, %d", gpr_names[rs], gpr_names[rt], simm << 2); return SCPE_OK;
    case 0x05: fprintf(of, "bne %s, %s, %d", gpr_names[rs], gpr_names[rt], simm << 2); return SCPE_OK;
    case 0x09: fprintf(of, "addiu %s, %s, %d", gpr_names[rt], gpr_names[rs], simm); return SCPE_OK;
    case 0x0C: fprintf(of, "andi %s, %s, 0x%x", gpr_names[rt], gpr_names[rs], MIPS_IMM(inst)); return SCPE_OK;
    case 0x0D: fprintf(of, "ori %s, %s, 0x%x", gpr_names[rt], gpr_names[rs], MIPS_IMM(inst)); return SCPE_OK;
    case 0x0F: fprintf(of, "lui %s, 0x%x", gpr_names[rt], MIPS_IMM(inst)); return SCPE_OK;
    case 0x10:
        if (rs == 0) fprintf(of, "mfc0 %s, $%u", gpr_names[rt], rd);
        else if (rs == 4) fprintf(of, "mtc0 %s, $%u", gpr_names[rt], rd);
        else if (inst == 0x42000018u) fprintf(of, "eret");
        else fprintf(of, "cop0 0x%08x", inst);
        return SCPE_OK;
    case 0x23: fprintf(of, "lw %s, %d(%s)", gpr_names[rt], simm, gpr_names[rs]); return SCPE_OK;
    case 0x2B: fprintf(of, "sw %s, %d(%s)", gpr_names[rt], simm, gpr_names[rs]); return SCPE_OK;
    default:
        fprintf(of, ".word 0x%08x", inst);
        return SCPE_OK;
    }
}

t_stat parse_sym(CONST char *cptr, t_addr addr, UNIT *uptr, t_value *val, int32 sw)
{
    unsigned long v = 0;
    if (sscanf(cptr, "%lx", &v) != 1)
        return SCPE_ARG;
    *val = (t_value)v;
    return SCPE_OK;
}
