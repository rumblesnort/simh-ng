/* mips_machines.h: DEC MIPS (DECstation / DECsystem) machine profiles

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
     [R3000UM]   MIPS R3000 / R2000 RISC Architecture (Kane & Heinrich)
     [R4400UM]   MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich, 1994)
     [TCHW]      TURBOchannel Hardware Specification (EK-369AA-OD-006)
     [KN01SYS]   DECstation 3100/2100 (PMAX/PMIN, KN01) Functional Specification
     [KN02SYS]   DECstation 5000/200 & DECsystem 5200 (3MAX, KN02) System Manual
     [KN02BASYS] DECstation 5000/120, 5000/125, 5000/133, 5000/150 (3MIN, KN02-BA/KN04-BA)
     [KN02CASYS] Personal DECstation 5000/20, 5000/25, 5000/33, 5000/50 (MAXINE, KN02-CA/KN04-CA)
     [KN05SYS]   DECstation 5000/240, 5000/260 & DECsystem 5900, 5900/260 (3MAX+, KN03/KN05)
     [KN210SYS]  DECsystem 5400 (MIPSfair, KN210) Q-bus System Manual
     [KN220SYS]  DECsystem 5500 (MIPSfair-2, KN220) Q-bus System Manual
     [KN230SYS]  DECsystem 5100 (MIPSmate, KN230) System Manual
     [KN5800SYS] DECsystem 5800 Series (5810/5820/5830/5840, Isis, KN5800) XMI/VAXBI SMP
     [NETBSD]    NetBSD/pmax (sys/arch/pmax/include/dec_prom.h, systype.h) - factual IDs only
*/

#ifndef _MIPS_MACHINES_H_
#define _MIPS_MACHINES_H_ 0

#if defined(MIPS_MACH_PMAX)
/* DECstation 3100 (16.67 MHz R2000) & DECstation 2100 (12.5 MHz R2000, PMIN) - KN01 */
#define MIPS_MACH_SIM_NAME      "PMAX"
#define MIPS_MACH_BANNER        "DECstation 3100 / 2100 (KN01 / PMAX)"
#define MIPS_MACH_CPU_BANNER    "MIPS R2000 16.67MHz/12.5MHz + R2010 FPU"
#define MIPS_MACH_CPU_DESC      "DECstation 3100 / 2100 (KN01 / PMAX) MIPS R2000 @ 16.67/12.5 MHz, DC7061 SII, Am7990 LANCE, DC7085"
#define MIPS_MACH_PRID          0x00000120u
#define MIPS_MACH_FIR           0x00000200u
#define MIPS_MACH_IS_R3000      TRUE
#define MIPS_MACH_INITMEM       (16u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (24u * 1024u * 1024u)

#elif defined(MIPS_MACH_MAXINE)
/* Personal DECstation 5000/20, 5000/25, 5000/33 (R3000, KN02-CA) & 5000/50 (R4000, KN04-CA) */
#define MIPS_MACH_SIM_NAME      "MAXINE"
#define MIPS_MACH_BANNER        "Personal DECstation 5000/20, /25, /33, /50 (KN02-CA / KN04-CA / MAXINE)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 (20/25/33MHz) / R4000 (50MHz)"
#define MIPS_MACH_CPU_DESC      "Personal DECstation 5000/20,/25,/33,/50 (KN02-CA/KN04-CA / MAXINE) IOASIC + TURBOchannel"
#define MIPS_MACH_PRID          0x00000430u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_INITMEM       (32u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (40u * 1024u * 1024u)

#elif defined(MIPS_MACH_3MIN)
/* DECstation 5000/120, 5000/125, 5000/133 (R3000, KN02-BA) & 5000/150 (R4000, KN04-BA) */
#define MIPS_MACH_SIM_NAME      "3MIN"
#define MIPS_MACH_BANNER        "DECstation 5000/120, /125, /133, /150 (KN02-BA / KN04-BA / 3MIN)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 (20/25/33MHz) / R4000 (50MHz)"
#define MIPS_MACH_CPU_DESC      "DECstation 5000/120,/125,/133,/150 (KN02-BA/KN04-BA / 3MIN) IOASIC + TURBOchannel"
#define MIPS_MACH_PRID          0x00000430u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (128u * 1024u * 1024u)

#elif defined(MIPS_MACH_3MAX)
/* DECstation 5000/200 & DECsystem 5200 (25 MHz R3000, KN02) */
#define MIPS_MACH_SIM_NAME      "3MAX"
#define MIPS_MACH_BANNER        "DECstation 5000/200 & DECsystem 5200 (KN02 / 3MAX)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 25MHz + R3010 FPU"
#define MIPS_MACH_CPU_DESC      "DECstation 5000/200 & DECsystem 5200 (KN02 / 3MAX) MIPS R3000 @ 25 MHz, TURBOchannel, PMAZ-AA, PMAD-AA, DC7085"
#define MIPS_MACH_PRID          0x00000230u
#define MIPS_MACH_FIR           0x00000300u
#define MIPS_MACH_IS_R3000      TRUE
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (480u * 1024u * 1024u)

#elif defined(MIPS_MACH_3MAXPLUS)
/* DECstation 5000/240 (40 MHz R3000, KN03), 5000/260 (60 MHz R4400, KN05), DECsystem 5900 & 5900/260 */
#define MIPS_MACH_SIM_NAME      "3MAXPLUS"
#define MIPS_MACH_BANNER        "DECstation 5000/240, /260 & DECsystem 5900, 5900/260 (KN03 / KN05 / 3MAX+)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 (40MHz) / R4400SC (60MHz) + FPU"
#define MIPS_MACH_CPU_DESC      "DECstation 5000/240,/260 & DECsystem 5900/260 (KN03/KN05 / 3MAX+) MIPS R4400SC @ 60 MHz (16KB I / 8KB D / 1MB L2, 1-4 CPUs, 16M-480M RAM)"
#define MIPS_MACH_PRID          0x00000450u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (480u * 1024u * 1024u)

#elif defined(MIPS_MACH_MIPSMATE)
/* DECsystem 5100 (20 MHz R3000, KN230) */
#define MIPS_MACH_SIM_NAME      "MIPSMATE"
#define MIPS_MACH_BANNER        "DECsystem 5100 (KN230 / MIPSmate)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 20MHz + R3010 FPU"
#define MIPS_MACH_CPU_DESC      "DECsystem 5100 (KN230 / MIPSmate) MIPS R3000 @ 20 MHz, DC7061 SII, Am7990 LANCE, DC7085"
#define MIPS_MACH_PRID          0x00000230u
#define MIPS_MACH_FIR           0x00000300u
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (128u * 1024u * 1024u)

#elif defined(MIPS_MACH_MIPSFAIR)
/* DECsystem 5400 (20 MHz R3000, KN210, MIPSfair) & DECsystem 5500 (30 MHz R3000A, KN220, MIPSfair-2) */
#define MIPS_MACH_SIM_NAME      "MIPSFAIR"
#define MIPS_MACH_BANNER        "DECsystem 5400 & 5500 (KN210 / KN220 / MIPSfair)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 (20MHz) / R3000A (30MHz) Q-bus"
#define MIPS_MACH_CPU_DESC      "DECsystem 5400 & 5500 (KN210/KN220 / MIPSfair) MIPS R3000/R3000A, CQBIC Q22-bus, CVAX SSC, MSCP RQ, LANCE"
#define MIPS_MACH_PRID          0x00000230u
#define MIPS_MACH_FIR           0x00000300u
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (128u * 1024u * 1024u)

#elif defined(MIPS_MACH_ISIS)
/* DECsystem 5800 Series: 5810, 5820, 5830, 5840 (25 MHz R3000, 1-4 CPUs, KN5800, XMI/VAXBI) */
#define MIPS_MACH_SIM_NAME      "ISIS"
#define MIPS_MACH_BANNER        "DECsystem 5800 Series 5810/5820/5830/5840 (KN5800 / Isis)"
#define MIPS_MACH_CPU_BANNER    "MIPS R3000 25MHz (1-4 CPUs, XMI/VAXBI)"
#define MIPS_MACH_CPU_DESC      "DECsystem 5800 Series (5810/5820/5830/5840, KN5800 / Isis) 1-4x MIPS R3000 @ 25MHz, XMI/VAXBI, KDM70 MSCP, CVAX SSC"
#define MIPS_MACH_PRID          0x00000230u
#define MIPS_MACH_FIR           0x00000300u
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (256u * 1024u * 1024u)

#elif defined(MIPS_MACH_NEWS5000)
/* Sony NEWS NWS-5000 Series (R4400 Big-Endian, APbus) */
#define MIPS_MACH_SIM_NAME      "NEWS5000"
#define MIPS_MACH_BANNER        "Sony NEWS NWS-5000 Series (R4400 Big-Endian, APbus)"
#define MIPS_MACH_CPU_BANNER    "MIPS R4400SC Big-Endian + R4010 FPU"
#define MIPS_MACH_CPU_DESC      "Sony NEWS NWS-5000 (R4400SC Big-Endian, APbus, Z85230 ESCC, MK48T02 RTC, IDROM)"
#define MIPS_MACH_PRID          0x00000440u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (256u * 1024u * 1024u)

#elif defined(MIPS_MACH_IP22)
/* SGI Indy / Indigo2 / Challenge S (IP22 / IP24, R4000/R4400/R4600/R5000 Big-Endian) */
#define MIPS_MACH_SIM_NAME      "IP22"
#define MIPS_MACH_BANNER        "SGI Indy / Indigo2 / Challenge S (IP22 / IP24)"
#define MIPS_MACH_CPU_BANNER    "MIPS R4000 / R4400 / R4600 / R5000 Big-Endian"
#define MIPS_MACH_CPU_DESC      "SGI Indy / Indigo2 / Challenge S (IP22/IP24) MIPS R4x00/R5000 Big-Endian, IMC, HPC3, IOC2/INT2/INT3"
#define MIPS_MACH_PRID          0x00000450u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_RAM_BASE      0x08000000ULL
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (512u * 1024u * 1024u)

#elif defined(MIPS_MACH_IP27)
/* SGI Origin 200 (IP27 / Speedo, 1-2x R10000/R12000 Big-Endian, SN0 Hub/Bridge) */
#define MIPS_MACH_SIM_NAME      "IP27"
#define MIPS_MACH_BANNER        "SGI Origin 200 (IP27 / Speedo)"
#define MIPS_MACH_CPU_BANNER    "MIPS R10000 / R12000 64-bit MIPS IV Big-Endian"
#define MIPS_MACH_CPU_DESC      "SGI Origin 200 (IP27) MIPS R10000/R12000 64-bit MIPS IV, SN0 Hub, Bridge PCI, IOC3, QLogic ISP1040B"
#define MIPS_MACH_PRID          0x00000926u
#define MIPS_MACH_FIR           0x00000900u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_IS_R10K       TRUE
#define MIPS_MACH_IS_MIPS4      TRUE
#define MIPS_MACH_RAM_BASE      0ULL
#define MIPS_MACH_INITMEM       (512u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (512u * 1024u * 1024u) /* Stage 1-3 default; Stage 5 scales to 4 GB */

#elif defined(MIPS_MACH_MAGNUM)
/* MIPS Magnum R4000 (R4030 / Jazz, Little-Endian ARC) */
#define MIPS_MACH_SIM_NAME      "MAGNUM"
#define MIPS_MACH_BANNER        "MIPS Magnum R4000 (R4030 / Jazz, Little-Endian ARC)"
#define MIPS_MACH_CPU_BANNER    "MIPS R4000SC/R4400SC Little-Endian + R4010 FPU"
#define MIPS_MACH_CPU_DESC      "MIPS Magnum R4000 (R4030/Jazz, Little-Endian ARC, NS16550A, DS1287 RTC)"
#define MIPS_MACH_PRID          0x00000440u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (256u * 1024u * 1024u)

#else
/* Default: DECsystem 5900/260 (KN05-AA / 3MAX+) */
#define MIPS_MACH_DS5900        1
#define MIPS_MACH_SIM_NAME      "DS5900"
#define MIPS_MACH_BANNER        "DECsystem 5900/260 (KN05-AA / 3MAX+)"
#define MIPS_MACH_CPU_BANNER    "MIPS R4400SC 60MHz + R4010 FPU"
#define MIPS_MACH_CPU_DESC      "DECsystem 5900/260 (KN05-AA / 3MAX+) MIPS R4400SC @ 60 MHz 64-bit CPU with R4010 FPU (16KB I / 8KB D / 1MB L2, 1-4 CPUs, 16M-480M RAM)"
#define MIPS_MACH_PRID          0x00000450u
#define MIPS_MACH_FIR           0x00000500u
#define MIPS_MACH_IS_R3000      FALSE
#define MIPS_MACH_INITMEM       (64u * 1024u * 1024u)
#define MIPS_MACH_MAXMEM        (480u * 1024u * 1024u)
#endif

#ifndef MIPS_MACH_IS_R3000
#define MIPS_MACH_IS_R3000      TRUE
#endif

#ifndef MIPS_MACH_IS_R10K
#define MIPS_MACH_IS_R10K       FALSE
#endif

#ifndef MIPS_MACH_IS_MIPS4
#define MIPS_MACH_IS_MIPS4      FALSE
#endif

#ifndef MIPS_MACH_RAM_BASE
#define MIPS_MACH_RAM_BASE      0ULL
#endif

#endif /* _MIPS_MACHINES_H_ */
