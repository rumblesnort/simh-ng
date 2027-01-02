/* sparc_machines.h: Sun sun4u SPARC machine profiles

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
     [US12]    UltraSPARC User's Manual (Sun Microsystems, Part No. 802-7220-02)
     [US2I]    UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
     [SB100SM] Sun Blade 100 Service Manual (Sun Microsystems, Part No. 806-3416-10)
     [SB150SM] Sun Blade 150 Service Manual (Sun Microsystems, Part No. 816-4379-10)
     Factual VER.impl, device-tree, and PCI/SBus IDs cross-referenced with
     NetBSD/OpenBSD sparc64 and QEMU sun4u (no code copied).
*/

#ifndef _SPARC_MACHINES_H_
#define _SPARC_MACHINES_H_ 0

/* Bus architecture families */
#define SPARC_BUS_SBUS          1
#define SPARC_BUS_SABRE         2
#define SPARC_BUS_HUMMINGBIRD   3
#define SPARC_BUS_PSYCHO        4

/* Machine profile IDs (exposed to clean-room ASM PROM via OF_SRAM_BOARD_FLAGS) */
#define SPARC_MACH_ID_ULTRA1    0u
#define SPARC_MACH_ID_ULTRA1E   1u
#define SPARC_MACH_ID_ULTRA2    2u
#define SPARC_MACH_ID_ULTRA5    3u
#define SPARC_MACH_ID_BLADE100  4u
#define SPARC_MACH_ID_BLADE150  5u
#define SPARC_MACH_ID_E450      6u
#define SPARC_MACH_ID_NETRAT1   7u

/* UltraSPARC VER register values: Mfg=0x17 (Sun), MaxTL=5, MaxWin=7 */
#define US1_VER_VAL     ((0x0017ULL << 48) | (0x0010ULL << 32) | (0x22ULL << 24) | (5ULL << 8) | 7ULL)
#define US2_VER_VAL     ((0x0017ULL << 48) | (0x0011ULL << 32) | (0x20ULL << 24) | (5ULL << 8) | 7ULL)
#define US2I_VER_VAL    ((0x0017ULL << 48) | (0x0012ULL << 32) | (0x13ULL << 24) | (5ULL << 8) | 7ULL)
#define US2E_VER_VAL    ((0x0017ULL << 48) | (0x0013ULL << 32) | (0x14ULL << 24) | (5ULL << 8) | 7ULL)

#if defined(SPARC_MACH_ULTRA1)
#define SPARC_MACH_ID           SPARC_MACH_ID_ULTRA1
#define SPARC_MACH_SIM_NAME     "ULTRA1"
#define SPARC_MACH_BANNER       "Sun Ultra 1 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Ultra-1"
#define SPARC_MACH_OFW_MODEL    "SUNW,501-3082"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC"
#define SPARC_MACH_BOARD_PN     "501-3082"
#define SPARC_MACH_SERIAL       "S/N 735F1001"
#define SPARC_MACH_VER          US1_VER_VAL
#define SPARC_MACH_CLOCK_HZ     167000000u
#define SPARC_MACH_BUS          SPARC_BUS_SBUS
#define SPARC_MACH_HAS_FAS      0
#define SPARC_MACH_HAS_HME      0
#define SPARC_MACH_HAS_ERI      0
#define SPARC_MACH_IDPROM_MAC5  0x01u
#define SPARC_MACH_CPU_DESC     "Sun Ultra 1 (Neutron, P/N 501-3082, S/N 735F1001) UltraSPARC-I @ 167 MHz, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun SysIO STP2220 UPA-to-SBus Bridge & IOMMU (PA 0x1FE00000000)"
#define SPARC_MACH_EBUS_DESC    "SBus Slot/AuxIO Controller (sbus@1f,0)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 Timekeeper SRAM & IDPROM (MAC 08:00:20:AA:55:01, HostID 80AA5501)"
#define SPARC_MACH_SER_DESC     "Zilog Z8530 Dual ESCC (zs@f,1100000, ttya/ttyb console)"
#define SPARC_MACH_STOR_DESC    "NCR 53C9X SUNW,esp Fast SCSI-2 Controller (sbus@1f,0/SUNW,esp@e,8800000)"
#define SPARC_MACH_NET_DESC     "AMD Am7990 LANCE 10Mb Ethernet (sbus@1f,0/ledma@e,8400010/le@e,8c00000)"

#elif defined(SPARC_MACH_ULTRA1E)
#define SPARC_MACH_ID           SPARC_MACH_ID_ULTRA1E
#define SPARC_MACH_SIM_NAME     "ULTRA1E"
#define SPARC_MACH_BANNER       "Sun Ultra 1E (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Ultra-1"
#define SPARC_MACH_OFW_MODEL    "SUNW,501-2486"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC"
#define SPARC_MACH_BOARD_PN     "501-2486"
#define SPARC_MACH_SERIAL       "S/N 742F101E"
#define SPARC_MACH_VER          US1_VER_VAL
#define SPARC_MACH_CLOCK_HZ     200000000u
#define SPARC_MACH_BUS          SPARC_BUS_SBUS
#define SPARC_MACH_HAS_FAS      1
#define SPARC_MACH_HAS_HME      1
#define SPARC_MACH_HAS_ERI      0
#define SPARC_MACH_IDPROM_MAC5  0x1Eu
#define SPARC_MACH_CPU_DESC     "Sun Ultra 1E (Electron, P/N 501-2486, S/N 742F101E) UltraSPARC-I @ 200 MHz, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun SysIO STP2220 UPA-to-SBus Bridge & IOMMU (PA 0x1FE00000000)"
#define SPARC_MACH_EBUS_DESC    "SBus Slot/AuxIO Controller (sbus@1f,0)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 Timekeeper SRAM & IDPROM (MAC 08:00:20:AA:55:1E, HostID 80AA551E)"
#define SPARC_MACH_SER_DESC     "Zilog Z8530 Dual ESCC (zs@f,1100000, ttya/ttyb console)"
#define SPARC_MACH_STOR_DESC    "QLogic FAS366 STP2000 SUNW,fas Fast-Wide SCSI (sbus@1f,0/SUNW,fas@e,8800000)"
#define SPARC_MACH_NET_DESC     "Sun Happy Meal Ethernet STP2002QFP SUNW,hme 10/100 (sbus@1f,0/SUNW,hme@e,8c00000)"

#elif defined(SPARC_MACH_ULTRA2)
#define SPARC_MACH_ID           SPARC_MACH_ID_ULTRA2
#define SPARC_MACH_SIM_NAME     "ULTRA2"
#define SPARC_MACH_BANNER       "Sun Ultra 2 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Ultra-2"
#define SPARC_MACH_OFW_MODEL    "SUNW,501-3132"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC-II"
#define SPARC_MACH_BOARD_PN     "501-3132"
#define SPARC_MACH_SERIAL       "S/N 812F2002"
#define SPARC_MACH_VER          US2_VER_VAL
#define SPARC_MACH_CLOCK_HZ     300000000u
#define SPARC_MACH_BUS          SPARC_BUS_SBUS
#define SPARC_MACH_HAS_FAS      1
#define SPARC_MACH_HAS_HME      1
#define SPARC_MACH_HAS_ERI      0
#define SPARC_MACH_IDPROM_MAC5  0x02u
#define SPARC_MACH_CPU_DESC     "Sun Ultra 2 (Creator, P/N 501-3132, S/N 812F2002) UltraSPARC-II @ 300 MHz, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun SysIO STP2220 UPA-to-SBus Bridge & IOMMU (PA 0x1FE00000000)"
#define SPARC_MACH_EBUS_DESC    "SBus Slot/AuxIO Controller (sbus@1f,0)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 Timekeeper SRAM & IDPROM (MAC 08:00:20:AA:55:02, HostID 80AA5502)"
#define SPARC_MACH_SER_DESC     "Zilog Z8530 Dual ESCC (zs@f,1100000, ttya/ttyb console)"
#define SPARC_MACH_STOR_DESC    "QLogic FAS366 STP2000 SUNW,fas Fast-Wide SCSI (sbus@1f,0/SUNW,fas@e,8800000)"
#define SPARC_MACH_NET_DESC     "Sun Happy Meal Ethernet STP2002QFP SUNW,hme 10/100 (sbus@1f,0/SUNW,hme@e,8c00000)"

#elif defined(SPARC_MACH_BLADE100)
#define SPARC_MACH_ID           SPARC_MACH_ID_BLADE100
#define SPARC_MACH_SIM_NAME     "BLADE100"
#define SPARC_MACH_BANNER       "Sun Blade 100 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Sun-Blade-100"
#define SPARC_MACH_OFW_MODEL    "SUNW,375-3061"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC-IIe"
#define SPARC_MACH_BOARD_PN     "375-3061"
#define SPARC_MACH_SERIAL       "S/N 0145B100"
#define SPARC_MACH_VER          US2E_VER_VAL
#define SPARC_MACH_CLOCK_HZ     500000000u
#define SPARC_MACH_BUS          SPARC_BUS_HUMMINGBIRD
#define SPARC_MACH_HAS_FAS      0
#define SPARC_MACH_HAS_HME      0
#define SPARC_MACH_HAS_ERI      1
#define SPARC_MACH_IDPROM_MAC5  0x10u
#define SPARC_MACH_CPU_DESC     "Sun Blade 100 (Grover, P/N 375-3061, S/N 0145B100) UltraSPARC-IIe @ 500 MHz, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun Hummingbird (108e:a001) PCI Host Bridge & ALi M1535D+ (10b9:1533)"
#define SPARC_MACH_EBUS_DESC    "Sun RIO EBus3 Bridge (108e:1100, PCI 0:12.0)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 IDPROM & MC146818 RTC (MAC 08:00:20:AA:55:10, HostID 80AA5510)"
#define SPARC_MACH_SER_DESC     "NS16550D Serial UART on ALi M1535D+ (su@0,3f8, ttya console)"
#define SPARC_MACH_STOR_DESC    "ALi M5229 (10b9:5229) Dual-Channel PCI IDE/ATAPI (PCI 0:13.0)"
#define SPARC_MACH_NET_DESC     "Sun RIO ERI 10/100 Ethernet (108e:1101, SUNW,eri, PCI 0:12.1)"

#elif defined(SPARC_MACH_BLADE150)
#define SPARC_MACH_ID           SPARC_MACH_ID_BLADE150
#define SPARC_MACH_SIM_NAME     "BLADE150"
#define SPARC_MACH_BANNER       "Sun Blade 150 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Sun-Blade-100"
#define SPARC_MACH_OFW_MODEL    "SUNW,375-3084"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC-IIe"
#define SPARC_MACH_BOARD_PN     "375-3084"
#define SPARC_MACH_SERIAL       "S/N 0238B150"
#define SPARC_MACH_VER          US2E_VER_VAL
#define SPARC_MACH_CLOCK_HZ     650000000u
#define SPARC_MACH_BUS          SPARC_BUS_HUMMINGBIRD
#define SPARC_MACH_HAS_FAS      0
#define SPARC_MACH_HAS_HME      0
#define SPARC_MACH_HAS_ERI      1
#define SPARC_MACH_IDPROM_MAC5  0x15u
#define SPARC_MACH_CPU_DESC     "Sun Blade 150 (Grover+, P/N 375-3084, S/N 0238B150) UltraSPARC-IIe @ 650 MHz, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun Hummingbird (108e:a001) PCI Host Bridge & ALi M1535D+ (10b9:1533)"
#define SPARC_MACH_EBUS_DESC    "Sun RIO EBus3 Bridge (108e:1100, PCI 0:12.0)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 IDPROM & MC146818 RTC (MAC 08:00:20:AA:55:15, HostID 80AA5515)"
#define SPARC_MACH_SER_DESC     "NS16550D Serial UART on ALi M1535D+ (su@0,3f8, ttya console)"
#define SPARC_MACH_STOR_DESC    "ALi M5229 (10b9:5229) Dual-Channel PCI IDE/ATAPI (PCI 0:13.0)"
#define SPARC_MACH_NET_DESC     "Sun RIO ERI 10/100 Ethernet (108e:1101, SUNW,eri, PCI 0:12.1)"

#elif defined(SPARC_MACH_E450)
#define SPARC_MACH_ID           SPARC_MACH_ID_E450
#define SPARC_MACH_SIM_NAME     "E450"
#define SPARC_MACH_BANNER       "Sun Enterprise 450 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Ultra-4"
#define SPARC_MACH_OFW_MODEL    "SUNW,501-4362"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC-II"
#define SPARC_MACH_BOARD_PN     "501-4362"
#define SPARC_MACH_SERIAL       "S/N 912F4500"
#define SPARC_MACH_VER          US2_VER_VAL
#define SPARC_MACH_CLOCK_HZ     400000000u
#define SPARC_MACH_BUS          SPARC_BUS_PSYCHO
#define SPARC_MACH_HAS_FAS      0
#define SPARC_MACH_HAS_HME      1
#define SPARC_MACH_HAS_ERI      0
#define SPARC_MACH_IDPROM_MAC5  0x45u
#define SPARC_MACH_CPU_DESC     "Sun Enterprise 450 (Tazmo, P/N 501-4362, S/N 912F4500) UltraSPARC-II @ 400 MHz, 4 MB E-cache, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun Psycho (108e:8000) Dual-PBM UPA-to-PCI Bridge (pci@1f,2000 66 MHz, pci@1f,4000 33 MHz)"
#define SPARC_MACH_EBUS_DESC    "Sun PCIO EBus2 STP2003QFP (108e:1000, pci@1f,4000/ebus@1) + PCF8584 I2C envctrl"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 Timekeeper SRAM & IDPROM (MAC 08:00:20:AA:55:45, HostID 80AA5545)"
#define SPARC_MACH_SER_DESC     "Siemens SAB 82532 Dual ESCC (se@14,400000, ttya/ttyb console)"
#define SPARC_MACH_STOR_DESC    "Dual Onboard Symbios SYM53C875 (1000:000f) UltraSCSI (scsi@2 glm0, scsi@3 glm1)"
#define SPARC_MACH_NET_DESC     "Sun PCIO Happy Meal Ethernet STP2003QFP (108e:1001, SUNW,hme, pci@1f,4000/network@1,1)"

#elif defined(SPARC_MACH_NETRAT1)
#define SPARC_MACH_ID           SPARC_MACH_ID_NETRAT1
#define SPARC_MACH_SIM_NAME     "NETRAT1"
#define SPARC_MACH_BANNER       "Sun Netra t1 100/105 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,UltraSPARC-IIi-cEngine"
#define SPARC_MACH_OFW_MODEL    "SUNW,375-0092"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC-IIi"
#define SPARC_MACH_BOARD_PN     "375-0092"
#define SPARC_MACH_SERIAL       "S/N 012NT100"
#define SPARC_MACH_VER          US2I_VER_VAL
#define SPARC_MACH_CLOCK_HZ     440000000u
#define SPARC_MACH_BUS          SPARC_BUS_SABRE
#define SPARC_MACH_HAS_FAS      0
#define SPARC_MACH_HAS_HME      1
#define SPARC_MACH_HAS_ERI      0
#define SPARC_MACH_IDPROM_MAC5  0x71u
#define SPARC_MACH_CPU_DESC     "Sun Netra t1 100/105 (Flapjack, P/N 375-0092, S/N 012NT100) UltraSPARC-IIi @ 440 MHz, 2 MB L2, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun Sabre SME1040 (108e:a000) + Dual Simba SME2411BGA-66 (108e:5000) PCI Bridges"
#define SPARC_MACH_EBUS_DESC    "Sun PCIO EBus2 STP2003QFP (108e:1000, PCI 1:1.0) + LOMlite (SUNW,lom)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 Timekeeper SRAM & IDPROM (MAC 08:00:20:AA:55:71, HostID 80AA5571)"
#define SPARC_MACH_SER_DESC     "Siemens SAB 82532 Dual ESCC (se@14,400000, LOM A/ttya, ttyb console)"
#define SPARC_MACH_STOR_DESC    "Dual Onboard Symbios SYM53C875 (1000:000f) UltraSCSI (scsi@2 glm0, scsi@3 glm1)"
#define SPARC_MACH_NET_DESC     "Dual Sun PCIO Happy Meal Ethernet STP2003QFP (108e:1001, SUNW,hme, hme0/hme1)"

#else /* SPARC_MACH_ULTRA5 (default) */
#define SPARC_MACH_ID           SPARC_MACH_ID_ULTRA5
#define SPARC_MACH_SIM_NAME     "ULTRA5"
#define SPARC_MACH_BANNER       "Sun Ultra 5 (sun4u)"
#define SPARC_MACH_OFW_NAME     "SUNW,Ultra-5_10"
#define SPARC_MACH_OFW_MODEL    "SUNW,375-0066"
#define SPARC_MACH_CPU_NAME     "SUNW,UltraSPARC-IIi"
#define SPARC_MACH_BOARD_PN     "375-0066"
#define SPARC_MACH_SERIAL       "S/N 928H5005"
#define SPARC_MACH_VER          US2I_VER_VAL
#define SPARC_MACH_CLOCK_HZ     333000000u
#define SPARC_MACH_BUS          SPARC_BUS_SABRE
#define SPARC_MACH_HAS_FAS      0
#define SPARC_MACH_HAS_HME      1
#define SPARC_MACH_HAS_ERI      0
#define SPARC_MACH_IDPROM_MAC5  0x05u
#define SPARC_MACH_CPU_DESC     "Sun Ultra 5 (Darwin, P/N 375-0066, S/N 928H5005) UltraSPARC-IIi SME1040 @ 333 MHz, 64-bit SPARC v9"
#define SPARC_MACH_BUS_DESC     "Sun Sabre SME1040 (108e:a000) + Dual Simba SME2411BGA-66 (108e:5000) PCI Bridges"
#define SPARC_MACH_EBUS_DESC    "Sun PCIO EBus2 STP2003QFP (108e:1000, PCI 1:1.0)"
#define SPARC_MACH_RTC_DESC     "ST M48T59 P/N 525-1430 Timekeeper SRAM & IDPROM (MAC 08:00:20:AA:55:05, HostID 80AA5505)"
#define SPARC_MACH_SER_DESC     "Siemens SAB 82532 Dual ESCC (se@14,400000) + NS87317 (su@14,3062f8)"
#define SPARC_MACH_STOR_DESC    "CMD Technology PCI0646 (1095:0646) Dual-Channel PCI IDE/ATAPI (PCI 1:3.0)"
#define SPARC_MACH_NET_DESC     "Sun PCIO Happy Meal Ethernet STP2003QFP (108e:1001, SUNW,hme, PCI 1:1.1)"
#endif

#endif /* _SPARC_MACHINES_H_ */
