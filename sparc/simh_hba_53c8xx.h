/* simh_hba_53c8xx.h: Clean-room Symbios 53C875 SCRIPTS SCSI HBA core (Layer 3)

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

   Standards / Manuals Cited:
     [SYM53C875] Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
     [SPC-3]     INCITS 408-2005 SCSI Primary Commands - 3
     [SBC-2]     INCITS 405-2005 SCSI Block Commands - 2
     [SSC-2]     INCITS 380-2003 SCSI Stream Commands - 2

   Architecture-neutral design:
     Zero platform-specific headers. Host boards (sparc/ultra5, alpha, x86)
     provide PCI config/BAR wiring and a SIMH_53C8XX_BUS callback struct for
     guest-RAM DMA (with IOMMU translation + atomic JIT SMC invalidation),
     IRQ assertion, and wake signaling. All SCRIPTS execution, DMA, SMC
     invalidation, and IRQ updates execute strictly on the simulator CPU thread.
*/

#ifndef _SIMH_HBA_53C8XX_H_
#define _SIMH_HBA_53C8XX_H_

#include "simh_proto_scsi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SIMH_53C8XX_PCI_VID       0x1000u
#define SIMH_53C8XX_PCI_DID_875   0x000Fu
#define SIMH_53C8XX_PCI_REV_875   0x04u
#define SIMH_53C8XX_PCI_SUBVID    0x1000u
#define SIMH_53C8XX_PCI_SUBID     0x1000u

#define SIMH_53C8XX_REG_SIZE      256u
#define SIMH_53C8XX_RAM_SIZE      4096u
#define SIMH_53C8XX_MAX_TARGETS   16u
#define SIMH_53C8XX_DATA_BUF_SZ   (2u * 1024u * 1024u) /* Solaris glm issues up to 1 MB transfers */
#define SIMH_53C8XX_MSG_BUF_SZ    64u
#define SIMH_53C8XX_CDB_BUF_SZ    16u
#define SIMH_53C8XX_MAX_STEPS     512u

/* [SYM53C875] §5.1 Register Offsets */
#define N8XX_SCNTL0               0x00u
#define N8XX_SCNTL1               0x01u
#define N8XX_SCNTL2               0x02u
#define N8XX_SCNTL3               0x03u
#define N8XX_SCID                 0x04u
#define N8XX_SXFER                0x05u
#define N8XX_SDID                 0x06u
#define N8XX_GPREG                0x07u
#define N8XX_SFBR                 0x08u
#define N8XX_SOCL                 0x09u
#define N8XX_SSID                 0x0Au
#define N8XX_SBCL                 0x0Bu
#define N8XX_DSTAT                0x0Cu
#define N8XX_SSTAT0               0x0Du
#define N8XX_SSTAT1               0x0Eu
#define N8XX_SSTAT2               0x0Fu
#define N8XX_DSA                  0x10u
#define N8XX_ISTAT                0x14u
#define N8XX_CTEST0               0x18u
#define N8XX_CTEST1               0x19u
#define N8XX_CTEST2               0x1Au
#define N8XX_CTEST3               0x1Bu
#define N8XX_TEMP                 0x1Cu
#define N8XX_DFIFO                0x20u
#define N8XX_CTEST4               0x21u
#define N8XX_CTEST5               0x22u
#define N8XX_CTEST6               0x23u
#define N8XX_DBC                  0x24u
#define N8XX_DCMD                 0x27u
#define N8XX_DNAD                 0x28u
#define N8XX_DSP                  0x2Cu
#define N8XX_DSPS                 0x30u
#define N8XX_SCRATCHA             0x34u
#define N8XX_DMODE                0x38u
#define N8XX_DIEN                 0x39u
#define N8XX_SWT                  0x3Au
#define N8XX_DCNTL                0x3Bu
#define N8XX_ADDER                0x3Cu
#define N8XX_SIEN0                0x40u
#define N8XX_SIEN1                0x41u
#define N8XX_SIST0                0x42u
#define N8XX_SIST1                0x43u
#define N8XX_SLPAR                0x44u
#define N8XX_SWIDE                0x45u
#define N8XX_MACNTL               0x46u
#define N8XX_GPCNTL               0x47u
#define N8XX_STIME0               0x48u
#define N8XX_STIME1               0x49u
#define N8XX_RESPID0              0x4Au
#define N8XX_RESPID1              0x4Bu
#define N8XX_STEST0               0x4Cu
#define N8XX_STEST1               0x4Du
#define N8XX_STEST2               0x4Eu
#define N8XX_STEST3               0x4Fu
#define N8XX_SIDL                 0x50u
#define N8XX_STEST4               0x52u
#define N8XX_SODL                 0x54u
#define N8XX_SBDL                 0x58u
#define N8XX_SCRATCHB             0x5Cu

/* [SYM53C875] SCSI Bus Phases (dcmd[26:24] / SBCL[2:0] / SSTAT1[2:0]) */
#define N8XX_PHASE_DATA_OUT       0u
#define N8XX_PHASE_DATA_IN        1u
#define N8XX_PHASE_CMD            2u
#define N8XX_PHASE_STATUS         3u
#define N8XX_PHASE_MSG_OUT        6u
#define N8XX_PHASE_MSG_IN         7u
#define N8XX_PHASE_BUS_FREE       8u

/* [SYM53C875] ISTAT bits */
#define N8XX_ISTAT_DIP            0x01u
#define N8XX_ISTAT_SIP            0x02u
#define N8XX_ISTAT_INTF           0x04u
#define N8XX_ISTAT_CON            0x08u
#define N8XX_ISTAT_SEM            0x10u
#define N8XX_ISTAT_SIGP           0x20u
#define N8XX_ISTAT_SRST           0x40u
#define N8XX_ISTAT_ABRT           0x80u

/* [SYM53C875] DSTAT bits */
#define N8XX_DSTAT_IID            0x01u
#define N8XX_DSTAT_SIR            0x04u
#define N8XX_DSTAT_SSI            0x08u
#define N8XX_DSTAT_ABRT           0x10u
#define N8XX_DSTAT_BF             0x20u
#define N8XX_DSTAT_MDPE           0x40u
#define N8XX_DSTAT_DFE            0x80u

/* [SYM53C875] SIST0 / SIST1 bits */
#define N8XX_SIST0_PAR            0x01u
#define N8XX_SIST0_RST            0x02u
#define N8XX_SIST0_UDC            0x04u
#define N8XX_SIST0_SGE            0x08u
#define N8XX_SIST0_RSL            0x10u
#define N8XX_SIST0_SEL            0x20u
#define N8XX_SIST0_CMP            0x40u
#define N8XX_SIST0_MA             0x80u

#define N8XX_SIST1_HTH            0x01u
#define N8XX_SIST1_GEN            0x02u
#define N8XX_SIST1_STO            0x04u
#define N8XX_SIST1_SBMC           0x10u

/* [SYM53C875] DMODE / DCNTL bits */
#define N8XX_DMODE_MAN            0x01u /* Manual Start Mode lives in DMODE[0] */
#define N8XX_DCNTL_COM            0x01u /* 53C700/710 Compatibility lives in DCNTL[0] */
#define N8XX_DCNTL_STD            0x04u
#define N8XX_DCNTL_SSM            0x10u

/* [SYM53C875] SCNTL1 bits */
#define N8XX_SCNTL1_RST           0x08u
#define N8XX_SCNTL1_CON           0x10u

typedef struct SIMH_53C8XX_BUS {
    void *ctx;
    bool (*dma_read)(void *ctx, uint32_t dma_addr, uint8_t *dst, uint32_t len);
    bool (*dma_write)(void *ctx, uint32_t dma_addr, const uint8_t *src, uint32_t len);
    void (*set_irq)(void *ctx, bool level);
    void (*wake_cpu)(void *ctx);
    SIMH_SCSI_DEV *targets[SIMH_53C8XX_MAX_TARGETS];
} SIMH_53C8XX_BUS;

typedef struct SIMH_53C8XX {
    SIMH_53C8XX_BUS bus;
    uint8_t  regs[SIMH_53C8XX_REG_SIZE];
    uint8_t  ram[SIMH_53C8XX_RAM_SIZE];
    uint32_t ram_bar_base;
    bool     ram_bar_enabled;
    bool     irq_level;
    bool     scripts_running;
    bool     waiting_reselect;
    bool     carry;
    bool     trace;
    int      channel_id;

    /* Active SCSI bus / target transaction state */
    int      active_target;       /* -1 = bus free */
    uint8_t  active_lun;
    uint8_t  phase;               /* N8XX_PHASE_* */
    uint8_t  status_byte;
    bool     cmd_pending_write;
    uint64_t write_offset;
    uint32_t write_len;
    bool     post_msg_in_to_cmd;
    bool     post_msg_in_to_status;

    /* Buffers */
    uint8_t  cdb[SIMH_53C8XX_CDB_BUF_SZ];
    uint32_t cdb_len;
    uint8_t  msg_out[SIMH_53C8XX_MSG_BUF_SZ];
    uint32_t msg_out_len;
    uint8_t  msg_in[SIMH_53C8XX_MSG_BUF_SZ];
    uint32_t msg_in_pos;
    uint32_t msg_in_len;
    uint8_t *data_buf;            /* allocated lazily or via init (256 KiB) */
    uint32_t data_pos;
    uint32_t data_len;

    /* Diagnostics */
    uint64_t stat_scripts_insns;
    uint64_t stat_selects;
    uint64_t stat_cmds;
    uint64_t stat_irqs;
} SIMH_53C8XX;

/* Lifecycle */
int  simh_53c8xx_init(SIMH_53C8XX *s, const SIMH_53C8XX_BUS *bus, int channel_id);
void simh_53c8xx_destroy(SIMH_53C8XX *s);
void simh_53c8xx_reset(SIMH_53C8XX *s);
void simh_53c8xx_set_ram_bar(SIMH_53C8XX *s, uint32_t base, bool enabled);
void simh_53c8xx_set_trace(SIMH_53C8XX *s, bool enable);

/* Register I/O (BAR0 I/O and BAR1 MMIO, little-endian byte semantics) */
uint8_t  simh_53c8xx_read_byte(SIMH_53C8XX *s, uint32_t off);
void     simh_53c8xx_write_byte(SIMH_53C8XX *s, uint32_t off, uint8_t val);
uint32_t simh_53c8xx_read_le(SIMH_53C8XX *s, uint32_t off, uint32_t size);
void     simh_53c8xx_write_le(SIMH_53C8XX *s, uint32_t off, uint32_t size, uint32_t val);

/* On-chip 4 KiB SCRIPTS RAM (BAR2, little-endian byte semantics) */
uint8_t  simh_53c8xx_ram_read_byte(const SIMH_53C8XX *s, uint32_t off);
void     simh_53c8xx_ram_write_byte(SIMH_53C8XX *s, uint32_t off, uint8_t val);

/* Bounded SCRIPTS execution pump (call strictly on simulator CPU thread) */
void simh_53c8xx_run_scripts(SIMH_53C8XX *s, uint32_t max_steps);

#ifdef __cplusplus
}
#endif

#endif /* _SIMH_HBA_53C8XX_H_ */