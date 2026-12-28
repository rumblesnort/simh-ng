/* ip22_defs.h: SGI Indy / Indigo2 / Challenge S (IP22 / IP24) definitions

   Copyright (c) 2026, Richard Fogle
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
     [SGI-IP22]   Silicon Graphics, Inc., Indy / Indigo2 / Challenge S
                  (IP22 / IP24) Hardware Architecture & Technical Reference
     [SGI-MC]     Silicon Graphics, Inc., MC / IMC (Indy Memory Controller)
                  Specification (PA 0x1FA00000, MEMCFG0/1, RPSS, SYSID)
     [SGI-HPC3]   Silicon Graphics, Inc., HPC3 (High-Performance Peripheral
                  Controller 3) Specification (PA 0x1FB80000, PBUS, DMA)
     [SGI-ARCS]   Silicon Graphics, Inc., ARCS (Advanced RISC Computing)
                  Firmware Specification (SPB 0x53435241, FirmwareVector,
                  SGI Volume Header 0x0BE5A941)
     [WD33C93B]   Western Digital WD33C93B SCSI-2 Bus Interface Controller
                  Data Sheet
     [SEEQ8003]   SEEQ Technology 8003 / 80C03 Ethernet Data Link Controller
                  Data Sheet
     [DS1286]     Dallas Semiconductor DS1286 Watchdog Timekeeper Data Sheet
     [Z8530]      Zilog Z8530 / Z85C30 SCC Technical Manual
     [R4400UM]    MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich)
     [NETBSD-SGI] NetBSD 11.1/sgimips (ip22.c, imcreg.h, hpcreg.h, int2reg.h,
                  iocreg.h, arcbios.h, wdsc.c, if_sq.c) - factual register
                  offsets, bitmasks, and ARCS ABI verification only; no code copied
     [IRIX65]     SGI IRIX 6.5.22 (sashARCS) - black-box boot testing only
*/

#ifndef _IP22_DEFS_H_
#define _IP22_DEFS_H_ 0

#include "mips_defs.h"

#define IP22_ROM_SIZE           (512u * 1024u)
#define IP22_RAM_BASE           0x08000000ULL
#define IP22_LOW_RAM_MAX        (368u * 1024u * 1024u)  /* 0x08000000..0x1EFFFFFF */
#define IP22_LOW_RAM_SPLIT      (256u * 1024u * 1024u)  /* Banks 0+1 when >368 MB */
#define IP22_HIGH_RAM_BASE      0x20000000ULL           /* Banks 2+3 above 0x1F000000 I/O hole */
#define IP22_LOW_ALIAS_SIZE     (512u * 1024u)

/* Physical Address Map ([SGI-MC], [SGI-HPC3], [NETBSD-SGI]) */
#define IP22_PHYS_IMC_BASE      0x1FA00000ULL
#define IP22_PHYS_IMC_END       0x1FA03000ULL

#define IP22_PHYS_NG1_BASE      0x1F0F0000ULL
#define IP22_PHYS_NG1_SIZE      0x00010000u

#define IP22_PHYS_HPC3_BASE     0x1FB80000ULL
#define IP22_PHYS_HPC3_END      0x1FC00000ULL

#define IP22_PHYS_SCSI0_DMA     0x1FB90000ULL
#define IP22_PHYS_SCSI1_DMA     0x1FB92000ULL
#define IP22_PHYS_ENET_DMA      0x1FB94000ULL

#define IP22_PHYS_SCSI0_PIO     0x1FBC0000ULL
#define IP22_PHYS_SCSI1_PIO     0x1FBC8000ULL
#define IP22_PHYS_ENET_PIO      0x1FBD4000ULL

#define IP22_PHYS_HAL2_BASE     0x1FBD8000ULL
#define IP22_PHYS_HAL2_END      0x1FBD8400ULL
#define IP22_PHYS_PBUS_DMA_BASE 0x1FBA0000ULL
#define IP22_PHYS_PBUS_DMA_END  0x1FBC0000ULL
#define IP22_PHYS_INT2_BASE     0x1FBD9000ULL
#define IP22_PHYS_IOC2_BASE     0x1FBD9800ULL
#define IP22_PHYS_SCC_BASE      0x1FBD9830ULL
#define IP22_PHYS_INT3_BASE     0x1FBD9880ULL
#define IP22_PHYS_RTC_BASE      0x1FBE0000ULL

/* Internal clean-room ARCS PROM service doorbell (unused PBUS hole) */
#define IP22_PHYS_ARCS_DOORBELL 0x1FBF8000ULL

#define IP22_PHYS_ROM_BASE      0x1FC00000ULL
#define IP22_PHYS_ROM_END       0x1FC80000ULL

/* IMC register offsets ([SGI-MC], [NETBSD-SGI] imcreg.h) */
#define IMC_CPUCTRL0            0x0004u
#define IMC_CPUCTRL1            0x000Cu
#define IMC_WDOG                0x0014u
#define IMC_SYSID               0x001Cu
#define IMC_RPSS_DIV            0x002Cu
#define IMC_RCOUNTER            0x0034u
#define IMC_GIO64ARB            0x0084u
#define IMC_CPUTIME             0x008Cu
#define IMC_GIOTIME             0x0094u
#define IMC_MEMCFG0             0x00C4u
#define IMC_MEMCFG1             0x00CCu
#define IMC_CPU_MEMACC          0x00D4u
#define IMC_GIO_MEMACC          0x00DCu
#define IMC_CPU_ERRSTAT         0x00ECu
#define IMC_GIO_ERRSTAT         0x00FCu
#define IMC_RPSS                0x1004u

/* IMC Virtual DMA (VDMA) registers ([SGI-MC], Linux sgimc.h) */
#define IMC_DMA_CAUSE           0x0164u
#define IMC_DMA_CTL             0x016Cu
#define IMC_DMA_TLB_HI0         0x0184u
#define IMC_DMA_TLB_LO0         0x018Cu
#define IMC_DMA_TLB_HI1         0x0194u
#define IMC_DMA_TLB_LO1         0x019Cu
#define IMC_DMA_TLB_HI2         0x01A4u
#define IMC_DMA_TLB_LO2         0x01ACu
#define IMC_DMA_TLB_HI3         0x01B4u
#define IMC_DMA_TLB_LO3         0x01BCu
#define IMC_DMA_MEMADR          0x2004u
#define IMC_DMA_MEMADR_D        0x200Cu
#define IMC_DMA_SIZE            0x2014u
#define IMC_DMA_STRIDE          0x201Cu
#define IMC_DMA_GIO_ADRS        0x202Cu
#define IMC_DMA_MODE            0x2034u
#define IMC_DMA_STDMA           0x203Cu
#define IMC_DMA_RUN             0x204Cu

/* INT2 / INT3 register offsets ([NETBSD-SGI] int2reg.h) */
#define INT2_LOCAL0_STATUS      0x03u
#define INT2_LOCAL0_MASK        0x07u
#define INT2_LOCAL1_STATUS      0x0Bu
#define INT2_LOCAL1_MASK        0x0Fu
#define INT2_MAP_STATUS         0x13u
#define INT2_MAP_MASK0          0x17u
#define INT2_MAP_MASK1          0x1Bu
#define INT2_MAP_POL            0x1Fu
#define INT2_TIMER_CLEAR        0x23u
#define INT2_ERROR_STATUS       0x27u
#define INT2_TIMER_0            0x33u
#define INT2_TIMER_1            0x37u
#define INT2_TIMER_2            0x3Bu
#define INT2_TIMER_CONTROL      0x3Fu

/* INT2/INT3 LOCAL0 bits */
#define INT2_L0_FIFO            (1u << 0)
#define INT2_L0_SCSI0           (1u << 1)
#define INT2_L0_SCSI1           (1u << 2)
#define INT2_L0_ENET            (1u << 3)
#define INT2_L0_GDMA            (1u << 4)
#define INT2_L0_PARALLEL        (1u << 5)
#define INT2_L0_GIO0            (1u << 6)
#define INT2_L0_MAP0            (1u << 7)

/* INT2/INT3 LOCAL1 bits */
#define INT2_L1_HPC3            (1u << 4)
#define INT2_L1_GIO2            (1u << 7) /* GIO slot 2 / Newport vertical retrace */

/* INT2/INT3 MAP bits */
#define INT2_MAP_KBDMS          (1u << 4)
#define INT2_MAP_SERIAL         (1u << 5)

/* IP22 / IP24 Hardware Model Profiles */
typedef struct {
    const char *name;           /* Short model name (e.g. "INDY-R4400") */
    const char *desc;           /* Full description */
    const char *arcs_sysid;     /* ARCS SystemId / board string */
    uint32 prid;                /* CP0 PRId */
    uint32 fir;                 /* CP1 FIR */
    uint32 cp0_config;          /* CP0 Config (BE=1 + cache sizes) */
    uint32 mhz;                 /* CPU clock MHz */
    uint32 l2_kb;               /* Secondary cache KB */
    uint32 max_ram_mb;          /* Maximum RAM MB */
    t_bool is_fullhouse;        /* TRUE = IP22 Indigo2 (INT2 + EISA), FALSE = IP24 Indy/Challenge S (INT3) */
    t_bool is_headless;         /* TRUE = Challenge S server */
    t_bool dual_scsi;           /* TRUE = 2x WD33C93B */
    uint32 ioc_sysid;           /* IOC_SYSID value */
    uint32 imc_sysid;           /* IMC_SYSID value */
} IP22_MODEL;

#define IP22_MOD_INDY_R4400         0
#define IP22_MOD_INDY_R4600         1
#define IP22_MOD_INDY_R5000         2
#define IP22_MOD_INDY_R4000         3
#define IP22_MOD_INDIGO2_R4400      4
#define IP22_MOD_INDIGO2_R4000      5
#define IP22_MOD_CHALLENGES_R4400   6
#define IP22_MOD_CHALLENGES_R4600   7
#define IP22_MOD_CHALLENGES_R5000   8
#define IP22_MOD_MAX                9

extern const IP22_MODEL ip22_models[IP22_MOD_MAX];
extern uint32 ip22_model_idx;

/* Interrupt helpers */
void ip22_int_set_local0(uint8 bit);
void ip22_int_clr_local0(uint8 bit);
void ip22_int_set_local1(uint8 bit);
void ip22_int_clr_local1(uint8 bit);
void ip22_int_set_map(uint8 bit);
void ip22_int_clr_map(uint8 bit);

/* Devices */
extern DEVICE rom_dev;
extern DEVICE ip22_dev;
extern DEVICE scc0_dev;
extern DEVICE rz_dev;
extern DEVICE sq_dev;
extern DEVICE ng1_dev;
extern DEVICE midi_dev;
extern DEVICE hal2_dev;

/* Serial MIDI helpers (Z8530 SCC0 Ch A / ttyd2) */
t_bool ip22_midi_is_attached(void);
void ip22_midi_tx_byte(uint8 b);
t_bool ip22_midi_rx_pop(uint8 *out);

/* HAL2 Audio & PBUS DMA helpers */
uint32 ip22_hal2_read(uint32 off);
void ip22_hal2_write(uint32 off, uint32 val);
uint32 ip22_pbus_dma_read(uint32 off);
void ip22_pbus_dma_write(uint32 off, uint32 val);

/* WDSC (WD33C93B + HPC3 SCSI DMA) */
uint32 ip22_wdsc_pio_read(uint32 bus, uint32 off);
void ip22_wdsc_pio_write(uint32 bus, uint32 off, uint32 val);
uint32 ip22_wdsc_dma_read(uint32 bus, uint32 off);
void ip22_wdsc_dma_write(uint32 bus, uint32 off, uint32 val);

/* SQ (SEEQ 8003 + HPC3 Ethernet DMA) */
uint32 ip22_sq_pio_read(uint32 off);
void ip22_sq_pio_write(uint32 off, uint32 val);
uint32 ip22_sq_dma_read(uint32 off);
void ip22_sq_dma_write(uint32 off, uint32 val);

/* NG1 (Newport GIO64 Graphics) */
uint32 ip22_ng1_read(uint32 off, uint32 width);
void ip22_ng1_write(uint32 off, uint32 width, uint32 val);

/* IOC2 8042 PS/2 Keyboard & Mouse */
void ip22_kbc_key_event(uint32 sim_key, uint32 state);
void ip22_kbc_mouse_event(int32 dx, int32 dy, t_bool b1, t_bool b2, t_bool b3);

/* SCC */
extern uint32 mips_scc_read(uint32 chip, uint32 offset);
extern void mips_scc_write(uint32 chip, uint32 offset, uint32 data);

/* IP22 RAM DMA helper (maps both low RAM 0x08000000.. and Indigo2 high RAM 0x20000000..) */
uint8 *ip22_dma_ram_ptr(t_uint64 pa, uint32 len);

#endif /* _IP22_DEFS_H_ */
