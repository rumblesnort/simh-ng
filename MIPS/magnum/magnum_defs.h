/* magnum_defs.h: MIPS Magnum R4000 (R4030 / Jazz) hardware definitions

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
     [ARC]        Advanced RISC Computing Specification, Version 1.2 (1992)
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
     [R4400UM]    MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich)
     [NS16550A]   National Semiconductor PC16550D UART Datasheet
     [MC146818]   Motorola MC146818A / Dallas DS1287 RTC Datasheet
     [NETBSD-ARC] NetBSD/arc (sys/arch/arc/jazz/) - factual address/offset
                  cross-reference only
*/

#ifndef _MAGNUM_DEFS_H_
#define _MAGNUM_DEFS_H_ 0

#include "../mips_defs.h"

/* Physical memory map [R4030] [NETBSD-ARC] */
#define MAGNUM_RAM_BASE         0x00000000ULL
#define MAGNUM_ROM_BASE         0x1FC00000ULL
#define MAGNUM_ROM_SIZE         (512u * 1024u)

/* Local I/O physical base (mapped by ARC/NT wired TLB to VA 0xE0000000) */
#define MAGNUM_IO_PHYS_BASE     0x80000000ULL
#define MAGNUM_IO_PHYS_SIZE     0x00010000ULL

/* R4030 Local Interrupt Source/Enable physical base (mapped to VA 0xFFFFD000) [R4030] */
#define MAGNUM_INT_PHYS_BASE    0xF0000000ULL
#define MAGNUM_INT_PHYS_SIZE    0x00001000ULL
#define R4030_LOCAL_INT_SRC     0x0000u   /* Read: (irq_bit + 1) << 2, 0 if none */
#define R4030_LOCAL_INT_ENABLE  0x0002u   /* R/W 16-bit local IRQ enable mask */

/* Jazz G364 / VXL484 Video Framebuffer & Control physical windows [R4030] [NETBSD-ARC] */
#define MAGNUM_FB_PHYS_BASE     0x40000000ULL
#define MAGNUM_FB_RAM_SIZE      (4u * 1024u * 1024u) /* 4 MB VRAM (G364 uses 2 MB, VXL484 uses 4 MB) */
#define MAGNUM_FB_PHYS_SIZE     0x01000000ULL        /* 16 MB window */
#define MAGNUM_G364_PHYS_BASE   0x60000000ULL
#define MAGNUM_G364_PHYS_SIZE   0x00400000ULL        /* Covers G364 + VXL484 (0x60000000..0x603FFFFF) */

/* EISA I/O and Memory windows [R4030] [NETBSD-ARC] */
#define MAGNUM_EISA_IO_BASE     0x90000000ULL
#define MAGNUM_EISA_IO_SIZE     0x01000000ULL
#define MAGNUM_EISA_MEM_BASE    0x91000000ULL
#define MAGNUM_EISA_MEM_SIZE    0x01000000ULL

/* MAGNUM device DEV_DEBUG flags */
#define MAGNUM_DBG_R4030        0x0001u
#define MAGNUM_DBG_IRQ          0x0002u
#define MAGNUM_DBG_DMA          0x0004u
#define MAGNUM_DBG_IO           0x0008u
#define MAGNUM_DBG_UNMAP        0x0010u
#define MAGNUM_DBG_RTC          0x0020u
#define MAGNUM_DBG_KBD          0x0040u

/* Sub-regions within MAGNUM_IO_PHYS_BASE (64 KB) */
#define MAGNUM_R4030_OFF        0x0000u   /* R4030 system controller & DMA */
#define MAGNUM_SONIC_OFF        0x1000u   /* DP83932 SONIC Ethernet */
#define MAGNUM_SCSI_OFF         0x2000u   /* NCR 53C94 SCSI (ASC) */
#define MAGNUM_FDC_OFF          0x3000u   /* 82077 / DP8473 Floppy */
#define MAGNUM_RTC_OFF          0x4000u   /* MC146818 / DS1287 RTC */
#define MAGNUM_KBD_OFF          0x5000u   /* i8042 PS/2 keyboard / mouse */
#define MAGNUM_COM1_OFF         0x6000u   /* NS16550A serial port 0 */
#define MAGNUM_COM2_OFF         0x7000u   /* NS16550A serial port 1 */
#define MAGNUM_LPT_OFF          0x8000u   /* Parallel port */
#define MAGNUM_NVRAM_OFF        0x9000u   /* 8 KB battery-backed NVRAM (0x9000..0xAFFF) [R4030] */
#define MAGNUM_NVRAM_SIZE       0x2000u
#define MAGNUM_MAC_OFF          0xB000u   /* Jazz SONIC Ethernet MAC address PROM (8 bytes) [R4030] */
#define MAGNUM_SOUND_OFF        0xC000u   /* Jazz audio controller (16 bytes) [R4030] [NETBSD-ARC] */
#define MAGNUM_HOSTFS_OFF       0xE000u   /* Clean-room Firmware HOSTFS doorbell [SIMH-HOSTFS] */
#define MAGNUM_LED_OFF          0xF000u   /* Diagnostic LED register (+4: FB mode ID for ARC) */

/* R4030 register offsets from MAGNUM_IO_PHYS_BASE [R4030] */
#define R4030_GCONFIG           0x0000u   /* Global configuration */
#define R4030_REVISION          0x0008u   /* Chipset revision */
#define R4030_CACHE_PT_FAIL     0x0010u   /* Cache/PT fail address */
#define R4030_DMA_TBL_BASE      0x0018u   /* Translation table base */
#define R4030_DMA_TBL_LIMIT     0x0020u   /* Translation table limit */
#define R4030_DMA_TBL_INVAL     0x0028u   /* Translation table invalidate */
#define R4030_NV_PROT           0x0030u   /* NVRAM protect register */
#define R4030_MEM_DIAG          0x0038u   /* Memory diagnostic */
#define R4030_DMA_BASE          0x0100u   /* 8 DMA channels x 0x20 bytes */
#define R4030_DMA_END           0x0200u
#define R4030_INTR_SRC          0x0200u   /* Interrupt source */
#define R4030_INTR_INV          0x0208u   /* Interrupt invalid */
#define R4030_INTR_MASK         0x0210u   /* Interrupt enable mask */
#define R4030_MEM_FAIL          0x0218u   /* Failed memory address */
#define R4030_INVALID_ADDR      0x0220u   /* Invalid address */
#define R4030_ITIMER_INTERVAL   0x0228u   /* Interval timer period (ms-1) */
#define R4030_ITIMER_RELOAD     0x0230u   /* Interval timer reload/ack */

/* NS16550A register offsets (1-byte spaced) [NS16550A] */
#define UART_RBR                0u        /* Read: RX buffer */
#define UART_THR                0u        /* Write: TX holding */
#define UART_DLL                0u        /* DLAB=1: divisor low */
#define UART_IER                1u        /* Interrupt enable */
#define UART_DLH                1u        /* DLAB=1: divisor high */
#define UART_IIR                2u        /* Read: interrupt ID */
#define UART_FCR                2u        /* Write: FIFO control */
#define UART_LCR                3u        /* Line control */
#define UART_MCR                4u        /* Modem control */
#define UART_LSR                5u        /* Line status */
#define UART_MSR                6u        /* Modem status */
#define UART_SCR                7u        /* Scratch */

#define UART_LSR_DR             0x01u     /* Data ready */
#define UART_LSR_THRE           0x20u     /* THR empty */
#define UART_LSR_TEMT           0x40u     /* Transmitter empty */
#define UART_LCR_DLAB           0x80u     /* Divisor latch access */

/* R4030 DMA channel register offsets (relative to R4030_DMA_BASE + ch * 0x20) [R4030] */
#define R4030_DMA_CH_SCSI       0u
#define R4030_DMA_CH_FLOPPY     1u
#define R4030_DMA_CH_AUDIO      2u
#define R4030_DMA_CH_PARALLEL   3u
#define R4030_DMA_MODE          0x00u
#define R4030_DMA_ENABLE        0x08u
#define R4030_DMA_COUNT         0x10u
#define R4030_DMA_ADDR          0x18u
#define R4030_DMA_EN_ENABLE     0x01u
#define R4030_DMA_EN_READ       0x02u     /* 1 = device -> memory (DMA read into RAM) */

/* R4030 local bus interrupt sources (Jazz/Magnum) [R4030] [NETBSD-ARC] */
#define MAGNUM_IRQ_LPT          (1u << 0)
#define MAGNUM_IRQ_FLOPPY       (1u << 1)
#define MAGNUM_IRQ_AUDIO        (1u << 2)
#define MAGNUM_IRQ_VIDEO        (1u << 3)
#define MAGNUM_IRQ_SONIC        (1u << 4)
#define MAGNUM_IRQ_SCSI         (1u << 5)
#define MAGNUM_IRQ_KBD          (1u << 6)
#define MAGNUM_IRQ_MOUSE        (1u << 7)
#define MAGNUM_IRQ_COM1         (1u << 8)
#define MAGNUM_IRQ_COM2         (1u << 9)
/* Shared ISA IRQ for 4-port 16550A MSER: mapped to unused Jazz local IRQ 9
 * (NT HALFXS.DLL Vector 26 = 17+9; R4030/Jazz HAL local device table only
 * enables bits 0..9 and COM2 is not published in magnum_arc.S). */
#define MAGNUM_IRQ_EISA_MSER    MAGNUM_IRQ_COM2

/* Board hooks shared between magnum_io.c and peripheral models */
void magnum_irq_set(uint32 bit);
void magnum_irq_clr(uint32 bit);
t_bool magnum_dma_enabled(uint32 ch);
t_bool magnum_dma_is_dev_to_mem(uint32 ch);
uint32 magnum_dma_count(uint32 ch);
uint32 magnum_dma_to_mem(uint32 ch, const uint8 *buf, uint32 len);
uint32 magnum_dma_from_mem(uint32 ch, uint8 *buf, uint32 len);
t_bool magnum_dma_read(uint32 dvma, uint8 *dst, uint32 len);
t_bool magnum_dma_write(uint32 dvma, const uint8 *src, uint32 len);

/* DP83932 SONIC Ethernet controller hooks (magnum_sonic.c) */
uint32 magnum_sonic_read(uint32 off);
void magnum_sonic_write(uint32 off, uint32 val);
void magnum_sonic_get_mac(uint8 out[6]);

/* NCR 53C94 SCSI controller hooks (magnum_scsi.c) */
uint32 magnum_scsi_read(uint32 reg);
void magnum_scsi_write(uint32 reg, uint32 val);

/* Jazz G364 / VXL484 framebuffer hooks (magnum_g364.c, magnum_vxl.c) */
t_uint64 magnum_g364_vram_read(uint32 off, uint32 width);
void magnum_g364_vram_write(uint32 off, uint32 width, t_uint64 val);
t_uint64 magnum_g364_reg_read(uint32 off);
void magnum_g364_reg_write(uint32 off, uint32 val);
uint32 magnum_fb_get_mode(void);

void magnum_vxl_reset(void);
t_bool magnum_vxl_dirty(void);
void magnum_vxl_clear_dirty(void);
void magnum_vxl_get_mode(uint32 *w, uint32 *h, uint32 *bpp);
t_bool magnum_vxl_irq_en(void);
void magnum_vxl_vblank(void);
uint32 magnum_vxl_pixel_rgb(uint32 x, uint32 y, const uint8 *vram, uint32 vram_size);
t_uint64 magnum_vxl_reg_read(uint32 off);
void magnum_vxl_reg_write(uint32 off, uint32 val);
void magnum_vxl_fill_write(uint32 off, uint32 val, uint8 *vram, uint32 vram_size);

/* Jazz Audio controller hooks (magnum_sound.c) */
uint32 magnum_sound_read(uint32 off);
void magnum_sound_write(uint32 off, uint32 val);
t_bool magnum_sound_is_active(void);
void magnum_sound_kick_dma(void);

/* 4-port ISA 16550A expansion + 4x USR56K modems (magnum_mser.c) */
t_bool magnum_mser_handles(uint32 port);
uint32 magnum_mser_read(uint32 port);
void magnum_mser_write(uint32 port, uint32 val);

/* i8042 PS/2 keyboard / mouse hooks (magnum_io.c) */
void magnum_kbc_key_event(uint32 sim_key, uint32 state);
void magnum_kbc_mouse_event(int32 dx, int32 dy, t_bool b1, t_bool b2, t_bool b3);
void magnum_kbc_type_string(const char *s);

#endif /* _MAGNUM_DEFS_H_ */
