/* simh_hba_53c8xx.c: Clean-room Symbios 53C875 SCRIPTS SCSI HBA core (Layer 3)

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
                 - Ch. 4: SCRIPTS Instruction Set (Block Move, I/O, RMW,
                   Transfer Control, Memory Move, Load/Store)
                 - Ch. 5: Register Set, Interrupt Masking (DSTAT/DIEN,
                   SIST0..1/SIEN0..1, ISTAT), On-Chip 4 KB RAM
     [SPC-3]     INCITS 408-2005 SCSI Primary Commands - 3
     [SBC-2]     INCITS 405-2005 SCSI Block Commands - 2
     [SSC-2]     INCITS 380-2003 SCSI Stream Commands - 2
*/

#include "simh_hba_53c8xx.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==================== Little-Endian Register Helpers ==================== */

static uint32_t reg_rd32(const SIMH_53C8XX *s, uint32_t off)
{
    if (off + 4u > SIMH_53C8XX_REG_SIZE)
        return 0u;
    return (uint32_t)s->regs[off + 0u] |
           ((uint32_t)s->regs[off + 1u] << 8) |
           ((uint32_t)s->regs[off + 2u] << 16) |
           ((uint32_t)s->regs[off + 3u] << 24);
}

static void reg_wr32(SIMH_53C8XX *s, uint32_t off, uint32_t val)
{
    if (off + 4u > SIMH_53C8XX_REG_SIZE)
        return;
    s->regs[off + 0u] = (uint8_t)(val & 0xFFu);
    s->regs[off + 1u] = (uint8_t)((val >> 8) & 0xFFu);
    s->regs[off + 2u] = (uint8_t)((val >> 16) & 0xFFu);
    s->regs[off + 3u] = (uint8_t)((val >> 24) & 0xFFu);
}

static void reg_wr24(SIMH_53C8XX *s, uint32_t off, uint32_t val)
{
    if (off + 3u > SIMH_53C8XX_REG_SIZE)
        return;
    s->regs[off + 0u] = (uint8_t)(val & 0xFFu);
    s->regs[off + 1u] = (uint8_t)((val >> 8) & 0xFFu);
    s->regs[off + 2u] = (uint8_t)((val >> 16) & 0xFFu);
}

static uint32_t u32_from_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ==================== DMA With On-Chip 4 KB RAM Routing ==================== */

static bool dma_read_any(SIMH_53C8XX *s, uint32_t addr, uint8_t *dst, uint32_t len)
{
    if (len == 0u)
        return true;
    if (s->ram_bar_enabled && addr >= s->ram_bar_base) {
        uint32_t off = addr - s->ram_bar_base;
        if (off < SIMH_53C8XX_RAM_SIZE && len <= SIMH_53C8XX_RAM_SIZE - off) {
            memcpy(dst, s->ram + off, len);
            return true;
        }
    }
    if (!s->bus.dma_read)
        return false;
    return s->bus.dma_read(s->bus.ctx, addr, dst, len);
}

static bool dma_write_any(SIMH_53C8XX *s, uint32_t addr, const uint8_t *src, uint32_t len)
{
    if (len == 0u)
        return true;
    if (s->ram_bar_enabled && addr >= s->ram_bar_base) {
        uint32_t off = addr - s->ram_bar_base;
        if (off < SIMH_53C8XX_RAM_SIZE && len <= SIMH_53C8XX_RAM_SIZE - off) {
            memcpy(s->ram + off, src, len);
            return true;
        }
    }
    if (!s->bus.dma_write)
        return false;
    return s->bus.dma_write(s->bus.ctx, addr, src, len);
}

/* ==================== Interrupt Aggregation ==================== */

static void update_irq(SIMH_53C8XX *s)
{
    uint8_t dstat = s->regs[N8XX_DSTAT] & 0x7Fu;
    uint8_t dien  = s->regs[N8XX_DIEN] & 0x7Fu;
    uint8_t sist0 = s->regs[N8XX_SIST0];
    uint8_t sist1 = s->regs[N8XX_SIST1];
    uint8_t sien0 = s->regs[N8XX_SIEN0];
    uint8_t sien1 = s->regs[N8XX_SIEN1];
    uint8_t istat = s->regs[N8XX_ISTAT];
    bool dip = ((dstat & dien) != 0u);
    bool sip = (((sist0 & sien0) != 0u) || ((sist1 & sien1) != 0u));
    bool intf = ((istat & N8XX_ISTAT_INTF) != 0u);
    bool level = (dip || sip || intf);

    if (dip) istat |= N8XX_ISTAT_DIP;
    else     istat &= (uint8_t)~N8XX_ISTAT_DIP;
    if (sip) istat |= N8XX_ISTAT_SIP;
    else     istat &= (uint8_t)~N8XX_ISTAT_SIP;
    if (s->active_target >= 0) istat |= N8XX_ISTAT_CON;
    else                       istat &= (uint8_t)~N8XX_ISTAT_CON;
    s->regs[N8XX_ISTAT] = istat;

    if (level != s->irq_level) {
        s->irq_level = level;
        if (level)
            s->stat_irqs++;
        if (s->trace) {
            fprintf(stderr, "[53C875 ch%d] IRQ=%u ISTAT=0x%02x DSTAT=0x%02x SIST=%02x%02x DSP=0x%08x\n",
                    s->channel_id, level ? 1u : 0u, istat, s->regs[N8XX_DSTAT],
                    sist1, sist0, reg_rd32(s, N8XX_DSP));
        }
        if (s->bus.set_irq)
            s->bus.set_irq(s->bus.ctx, level);
    }
}

static void raise_dstat(SIMH_53C8XX *s, uint8_t bit, bool stop)
{
    s->regs[N8XX_DSTAT] |= (uint8_t)(bit & 0x7Fu);
    if (stop)
        s->scripts_running = false;
    update_irq(s);
}

static void raise_sist0(SIMH_53C8XX *s, uint8_t bit, bool stop)
{
    s->regs[N8XX_SIST0] |= bit;
    if (stop)
        s->scripts_running = false;
    update_irq(s);
}

static void raise_sist1(SIMH_53C8XX *s, uint8_t bit, bool stop)
{
    s->regs[N8XX_SIST1] |= bit;
    if (stop)
        s->scripts_running = false;
    update_irq(s);
}

static void sync_phase_regs(SIMH_53C8XX *s)
{
    uint8_t ph = s->phase;
    if (ph <= 7u) {
        s->regs[N8XX_SBCL] = (uint8_t)((s->regs[N8XX_SBCL] & ~0x07u) | (ph & 0x07u));
        s->regs[N8XX_SSTAT1] = (uint8_t)((s->regs[N8XX_SSTAT1] & ~0x07u) | (ph & 0x07u));
        s->regs[N8XX_SSTAT2] = (uint8_t)((s->regs[N8XX_SSTAT2] & ~0x07u) | (ph & 0x07u));
    }
}

static void disconnect_target(SIMH_53C8XX *s)
{
    s->active_target = -1;
    s->active_lun = 0u;
    s->phase = N8XX_PHASE_BUS_FREE;
    s->cmd_pending_write = false;
    s->post_msg_in_to_cmd = false;
    s->post_msg_in_to_status = false;
    s->cdb_len = 0u;
    s->msg_out_len = 0u;
    s->msg_in_pos = 0u;
    s->msg_in_len = 0u;
    s->data_pos = 0u;
    s->data_len = 0u;
    s->regs[N8XX_SCNTL1] &= (uint8_t)~N8XX_SCNTL1_CON;
    s->regs[N8XX_ISTAT] &= (uint8_t)~N8XX_ISTAT_CON;
    s->regs[N8XX_SSID] = 0u;
    sync_phase_regs(s);
}

/* ==================== Lifecycle ==================== */

static void reset_regs(SIMH_53C8XX *s)
{
    memset(s->regs, 0, sizeof(s->regs));
    /* [SYM53C875] §5.1 power-on register defaults */
    s->regs[N8XX_SCNTL0]  = 0xC0u;
    s->regs[N8XX_SCID]    = 0x07u; /* default initiator ID 7 */
    s->regs[N8XX_DSTAT]   = N8XX_DSTAT_DFE;
    s->regs[N8XX_CTEST1]  = 0xF0u;
    s->regs[N8XX_CTEST2]  = 0x21u;
    s->regs[N8XX_CTEST3]  = (uint8_t)(SIMH_53C8XX_PCI_REV_875 << 4);
    s->regs[N8XX_RESPID0] = 0x80u; /* ID 7 */
    s->regs[N8XX_STEST1]  = 0x08u;
    s->regs[N8XX_STEST4]  = 0xC0u; /* Single-Ended (SE) mode */
    s->regs[N8XX_STIME0]  = 0x00u;
    s->regs[N8XX_GPREG]   = 0x1Fu;
    s->regs[N8XX_GPCNTL]  = 0x0Fu;

    s->irq_level = false;
    s->scripts_running = false;
    s->waiting_reselect = false;
    s->carry = false;
    disconnect_target(s);
}

int simh_53c8xx_init(SIMH_53C8XX *s, const SIMH_53C8XX_BUS *bus, int channel_id)
{
    if (!s)
        return -EINVAL;
    memset(s, 0, sizeof(*s));
    if (bus)
        s->bus = *bus;
    s->channel_id = channel_id;
    s->active_target = -1;
    s->data_buf = (uint8_t *)calloc(1u, SIMH_53C8XX_DATA_BUF_SZ);
    if (!s->data_buf)
        return -ENOMEM;
    reset_regs(s);
    return 0;
}

void simh_53c8xx_destroy(SIMH_53C8XX *s)
{
    if (!s)
        return;
    free(s->data_buf);
    s->data_buf = NULL;
}

void simh_53c8xx_reset(SIMH_53C8XX *s)
{
    if (!s)
        return;
    if (s->irq_level && s->bus.set_irq)
        s->bus.set_irq(s->bus.ctx, false);
    reset_regs(s);
}

void simh_53c8xx_set_ram_bar(SIMH_53C8XX *s, uint32_t base, bool enabled)
{
    if (!s)
        return;
    s->ram_bar_base = base & ~(SIMH_53C8XX_RAM_SIZE - 1u);
    s->ram_bar_enabled = enabled;
}

void simh_53c8xx_set_trace(SIMH_53C8XX *s, bool enable)
{
    if (s)
        s->trace = enable;
}

/* ==================== SCSI Phase Helpers ==================== */

static uint32_t scsi_cdb_length(uint8_t opcode)
{
    switch ((opcode >> 5) & 7u) {
    case 0: return 6u;
    case 1:
    case 2: return 10u;
    case 4: return 16u;
    case 5: return 12u;
    default: return 6u;
    }
}

static void queue_msg_in(SIMH_53C8XX *s, const uint8_t *bytes, uint32_t len)
{
    if (len > SIMH_53C8XX_MSG_BUF_SZ)
        len = SIMH_53C8XX_MSG_BUF_SZ;
    memcpy(s->msg_in, bytes, len);
    s->msg_in_pos = 0u;
    s->msg_in_len = len;
    s->phase = N8XX_PHASE_MSG_IN;
    sync_phase_regs(s);
}

static void process_msg_out(SIMH_53C8XX *s)
{
    uint32_t i = 0u;
    uint8_t reply[16];
    uint32_t rlen = 0u;

    while (i < s->msg_out_len) {
        uint8_t m = s->msg_out[i];
        if (m & 0x80u) {
            /* IDENTIFY */
            s->active_lun = m & 0x07u;
            i++;
        } else if (m == 0x01u && i + 1u < s->msg_out_len) {
            /* Extended message */
            uint32_t elen = s->msg_out[i + 1u];
            uint32_t total = (elen == 0u) ? 258u : (elen + 2u);
            if (i + total > s->msg_out_len)
                break; /* wait for rest of extended message */
            if (elen >= 1u && s->msg_out[i + 2u] == 0x03u && elen == 2u && rlen + 4u <= sizeof(reply)) {
                /* WDTR: reply narrow (0) or wide-16 (1) */
                uint8_t req_w = s->msg_out[i + 3u];
                reply[rlen++] = 0x01u;
                reply[rlen++] = 0x02u;
                reply[rlen++] = 0x03u;
                reply[rlen++] = (req_w >= 1u) ? 0x01u : 0x00u;
            } else if (elen >= 1u && s->msg_out[i + 2u] == 0x01u && elen == 3u && rlen + 5u <= sizeof(reply)) {
                /* SDTR: echo negotiated period/offset (cap offset at 16) */
                uint8_t per = s->msg_out[i + 3u];
                uint8_t off = s->msg_out[i + 4u];
                if (off > 16u) off = 16u;
                if (per < 12u && off > 0u) per = 12u; /* Ultra-SCSI 20 MT/s */
                reply[rlen++] = 0x01u;
                reply[rlen++] = 0x03u;
                reply[rlen++] = 0x01u;
                reply[rlen++] = per;
                reply[rlen++] = off;
            } else if (rlen + 1u <= sizeof(reply)) {
                reply[rlen++] = 0x07u; /* MESSAGE REJECT */
            }
            i += total;
        } else if (m == 0x20u || m == 0x21u || m == 0x22u) {
            /* Two-byte queue tag message */
            if (i + 2u > s->msg_out_len)
                break;
            i += 2u;
        } else if (m == 0x06u || m == 0x0Cu || m == 0x0Du) {
            /* ABORT / BUS DEVICE RESET / ABORT TAG */
            s->msg_out_len = 0u;
            disconnect_target(s);
            return;
        } else if (m == 0x08u) {
            /* NOP */
            i++;
        } else {
            /* Unknown single-byte msg: ignore */
            i++;
        }
    }

    if (i < s->msg_out_len) {
        memmove(s->msg_out, s->msg_out + i, s->msg_out_len - i);
        s->msg_out_len -= i;
        return; /* remain in MSG_OUT until extended message finishes */
    }
    s->msg_out_len = 0u;

    if (rlen > 0u) {
        s->post_msg_in_to_cmd = true;
        queue_msg_in(s, reply, rlen);
    } else {
        s->phase = N8XX_PHASE_CMD;
        sync_phase_regs(s);
    }
}

static void execute_active_cdb(SIMH_53C8XX *s)
{
    SIMH_SCSI_DEV *dev;
    SIMH_SCSI_RESP resp;
    int rc;

    if (s->active_target < 0 || s->active_target >= (int)SIMH_53C8XX_MAX_TARGETS) {
        disconnect_target(s);
        return;
    }
    dev = s->bus.targets[s->active_target];
    if (!dev || !dev->present) {
        disconnect_target(s);
        return;
    }

    s->stat_cmds++;
    s->data_pos = 0u;
    s->data_len = 0u;
    s->cmd_pending_write = false;

    /* Single-LUN targets: report unsupported LUN cleanly for LUN != 0 */
    if (s->active_lun != 0u) {
        uint8_t op = s->cdb[0];
        if (op == 0x12u) { /* INQUIRY */
            uint32_t alloc = (s->cdb_len >= 5u && s->cdb[4]) ? (uint32_t)s->cdb[4] : 36u;
            if (alloc > 96u) alloc = 96u;
            memset(s->data_buf, 0, alloc);
            s->data_buf[0] = 0x7Fu; /* PQ=011b unsupported LUN, type 0x1F */
            if (alloc >= 5u) s->data_buf[4] = 31u;
            s->data_len = alloc;
            s->status_byte = 0x00u;
            s->phase = N8XX_PHASE_DATA_IN;
            sync_phase_regs(s);
        } else if (op == 0x03u) { /* REQUEST SENSE */
            uint32_t alloc = (s->cdb_len >= 5u && s->cdb[4]) ? (uint32_t)s->cdb[4] : 18u;
            if (alloc > 18u) alloc = 18u;
            memset(s->data_buf, 0, alloc);
            if (alloc >= 14u) {
                s->data_buf[0] = 0x70u;
                s->data_buf[2] = 0x05u; /* ILLEGAL REQUEST */
                s->data_buf[7] = 10u;
                s->data_buf[12] = 0x25u; /* LOGICAL UNIT NOT SUPPORTED */
            }
            s->data_len = alloc;
            s->status_byte = 0x00u;
            s->phase = N8XX_PHASE_DATA_IN;
            sync_phase_regs(s);
        } else {
            s->status_byte = 0x02u; /* CHECK CONDITION */
            s->phase = N8XX_PHASE_STATUS;
            sync_phase_regs(s);
        }
        return;
    }

    memset(&resp, 0, sizeof(resp));
    rc = simh_proto_scsi_exec_cdb(dev, s->cdb, s->cdb_len,
                                  s->data_buf, SIMH_53C8XX_DATA_BUF_SZ, &resp);
    if (s->trace) {
        fprintf(stderr, "[53C875 ch%d] CDB t%u l%u op=0x%02x len=%u -> rc=%d st=0x%02x dir=%d dlen=%u\n",
                s->channel_id, (unsigned)s->active_target, (unsigned)s->active_lun,
                s->cdb[0], s->cdb_len, rc, resp.status, (int)resp.data_dir, resp.data_len);
    }
    s->status_byte = resp.status;
    if (resp.data_dir == SIMH_SCSI_DIR_IN && resp.data_len > 0u) {
        s->data_len = resp.data_len;
        s->phase = N8XX_PHASE_DATA_IN;
    } else if (resp.data_dir == SIMH_SCSI_DIR_OUT && resp.write_len > 0u) {
        if (resp.write_len > SIMH_53C8XX_DATA_BUF_SZ) {
            s->status_byte = 0x02u;
            dev->sense_key = 0x05u;
            dev->sense_asc = 0x24u;
            s->phase = N8XX_PHASE_STATUS;
        } else {
            s->cmd_pending_write = true;
            s->write_offset = resp.write_offset;
            s->write_len = resp.write_len;
            s->data_len = resp.write_len;
            s->phase = N8XX_PHASE_DATA_OUT;
        }
    } else {
        s->phase = N8XX_PHASE_STATUS;
    }
    sync_phase_regs(s);
}

/* ==================== Register Read / Write ==================== */

uint8_t simh_53c8xx_read_byte(SIMH_53C8XX *s, uint32_t off)
{
    uint8_t val;
    if (!s || off >= SIMH_53C8XX_REG_SIZE)
        return 0u;
    switch (off) {
    case N8XX_DSTAT:
        val = s->regs[N8XX_DSTAT];
        s->regs[N8XX_DSTAT] = N8XX_DSTAT_DFE; /* clear interrupt bits on read, keep DFE */
        update_irq(s);
        return val;
    case N8XX_SIST0:
        val = s->regs[N8XX_SIST0];
        s->regs[N8XX_SIST0] = 0u;
        update_irq(s);
        return val;
    case N8XX_SIST1:
        val = s->regs[N8XX_SIST1];
        s->regs[N8XX_SIST1] = 0u;
        update_irq(s);
        return val;
    case N8XX_CTEST2:
        val = s->regs[N8XX_CTEST2];
        if (s->regs[N8XX_ISTAT] & N8XX_ISTAT_SIGP) {
            val |= 0x40u;
            s->regs[N8XX_ISTAT] &= (uint8_t)~N8XX_ISTAT_SIGP;
        } else {
            val &= (uint8_t)~0x40u;
        }
        return val;
    case N8XX_ISTAT:
        update_irq(s);
        return s->regs[N8XX_ISTAT];
    case N8XX_SSTAT1:
        sync_phase_regs(s);
        return s->regs[N8XX_SSTAT1];
    case N8XX_SSTAT2:
        sync_phase_regs(s);
        return s->regs[N8XX_SSTAT2];
    case N8XX_SBCL:
        sync_phase_regs(s);
        return s->regs[N8XX_SBCL];
    default:
        return s->regs[off];
    }
}

void simh_53c8xx_write_byte(SIMH_53C8XX *s, uint32_t off, uint8_t val)
{
    if (!s || off >= SIMH_53C8XX_REG_SIZE)
        return;

    switch (off) {
    case N8XX_DSTAT:
    case N8XX_SIST0:
    case N8XX_SIST1:
    case N8XX_CTEST1:
    case N8XX_CTEST2:
    case N8XX_SSTAT0:
    case N8XX_SSTAT1:
    case N8XX_SSTAT2:
        /* Read-only status registers */
        return;

    case N8XX_SCNTL1:
        s->regs[N8XX_SCNTL1] = val;
        if (val & N8XX_SCNTL1_RST) {
            disconnect_target(s);
            raise_sist0(s, N8XX_SIST0_RST, true);
        }
        return;

    case N8XX_ISTAT:
        if (val & N8XX_ISTAT_SRST) {
            simh_53c8xx_reset(s);
            return;
        }
        if (val & N8XX_ISTAT_ABRT) {
            s->regs[N8XX_ISTAT] &= (uint8_t)~N8XX_ISTAT_ABRT;
            raise_dstat(s, N8XX_DSTAT_ABRT, true);
            return;
        }
        if (val & N8XX_ISTAT_INTF) {
            /* Write-1-to-clear INTF per [SYM53C875] §5.2 */
            s->regs[N8XX_ISTAT] &= (uint8_t)~N8XX_ISTAT_INTF;
        }
        if (val & N8XX_ISTAT_SEM)
            s->regs[N8XX_ISTAT] |= N8XX_ISTAT_SEM;
        else
            s->regs[N8XX_ISTAT] &= (uint8_t)~N8XX_ISTAT_SEM;
        if (val & N8XX_ISTAT_SIGP) {
            s->regs[N8XX_ISTAT] |= N8XX_ISTAT_SIGP;
            if (s->waiting_reselect) {
                /* Wake WAIT RESELECT using stored alternate jump target in DNAD */
                uint32_t alt = reg_rd32(s, N8XX_DNAD);
                s->waiting_reselect = false;
                reg_wr32(s, N8XX_DSP, alt);
                s->scripts_running = true;
                simh_53c8xx_run_scripts(s, SIMH_53C8XX_MAX_STEPS);
            }
        }
        update_irq(s);
        return;

    case N8XX_DIEN:
    case N8XX_SIEN0:
    case N8XX_SIEN1:
        s->regs[off] = val;
        update_irq(s);
        return;

    case N8XX_CTEST3:
        if (val & 0x04u) /* CLF: Clear DMA FIFO */
            s->regs[N8XX_DSTAT] |= N8XX_DSTAT_DFE;
        return;

    case N8XX_DCNTL:
        s->regs[N8XX_DCNTL] = (uint8_t)(val & ~N8XX_DCNTL_STD);
        if (val & N8XX_DCNTL_STD) {
            s->scripts_running = true;
            simh_53c8xx_run_scripts(s, (val & N8XX_DCNTL_SSM) ? 1u : SIMH_53C8XX_MAX_STEPS);
        }
        return;

    case N8XX_DSP + 3u:
        s->regs[off] = val;
        if (!(s->regs[N8XX_DMODE] & N8XX_DMODE_MAN)) {
            s->waiting_reselect = false;
            s->scripts_running = true;
            simh_53c8xx_run_scripts(s, (s->regs[N8XX_DCNTL] & N8XX_DCNTL_SSM) ? 1u : SIMH_53C8XX_MAX_STEPS);
        }
        return;

    default:
        s->regs[off] = val;
        return;
    }
}

uint32_t simh_53c8xx_read_le(SIMH_53C8XX *s, uint32_t off, uint32_t size)
{
    uint32_t v = 0u, i;
    for (i = 0u; i < size && i < 4u; i++)
        v |= ((uint32_t)simh_53c8xx_read_byte(s, off + i)) << (i * 8u);
    return v;
}

void simh_53c8xx_write_le(SIMH_53C8XX *s, uint32_t off, uint32_t size, uint32_t val)
{
    uint32_t i;
    for (i = 0u; i < size && i < 4u; i++)
        simh_53c8xx_write_byte(s, off + i, (uint8_t)((val >> (i * 8u)) & 0xFFu));
}

uint8_t simh_53c8xx_ram_read_byte(const SIMH_53C8XX *s, uint32_t off)
{
    if (!s || off >= SIMH_53C8XX_RAM_SIZE)
        return 0u;
    return s->ram[off];
}

void simh_53c8xx_ram_write_byte(SIMH_53C8XX *s, uint32_t off, uint8_t val)
{
    if (!s || off >= SIMH_53C8XX_RAM_SIZE)
        return;
    s->ram[off] = val;
}

/* ==================== SCRIPTS Engine ([SYM53C875] Ch. 4) ==================== */

static void exec_block_move(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd, uint32_t addr)
{
    uint32_t phase = (dcmd >> 24) & 7u;
    bool indirect = ((dcmd >> 29) & 1u) != 0u;
    bool table_ind = ((dcmd >> 28) & 1u) != 0u;
    uint32_t count = dcmd & 0x00FFFFFFu;
    uint32_t buf_addr = addr;

    s->regs[N8XX_DCMD] = (uint8_t)(dcmd >> 24);
    reg_wr24(s, N8XX_DBC, count);

    if (table_ind) {
        uint32_t dsa = reg_rd32(s, N8XX_DSA);
        uint32_t tbl_pa = dsa + (uint32_t)(int32_t)addr;
        uint8_t ent[8];
        if (!dma_read_any(s, tbl_pa, ent, 8u)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        count = u32_from_le(ent) & 0x00FFFFFFu;
        buf_addr = u32_from_le(ent + 4u);
    } else if (indirect) {
        uint8_t ptr[4];
        if (!dma_read_any(s, addr, ptr, 4u)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        buf_addr = u32_from_le(ptr);
    }

    reg_wr32(s, N8XX_DNAD, buf_addr);
    reg_wr24(s, N8XX_DBC, count);

    if (s->active_target < 0) {
        raise_sist0(s, N8XX_SIST0_UDC, true);
        return;
    }

    if (s->phase != phase) {
        /* [SYM53C875] §4.1: Phase mismatch raises SIST0.MA without advancing DSP */
        sync_phase_regs(s);
        raise_sist0(s, N8XX_SIST0_MA, true);
        return;
    }

    switch (phase) {
    case N8XX_PHASE_MSG_OUT: {
        uint32_t n = count;
        if (s->msg_out_len + n > SIMH_53C8XX_MSG_BUF_SZ)
            n = SIMH_53C8XX_MSG_BUF_SZ - s->msg_out_len;
        if (n > 0u && !dma_read_any(s, buf_addr, s->msg_out + s->msg_out_len, n)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        s->msg_out_len += n;
        s->regs[N8XX_SOCL] &= (uint8_t)~0x08u; /* clear ATN */
        reg_wr32(s, N8XX_DNAD, buf_addr + n);
        reg_wr24(s, N8XX_DBC, count - n);
        process_msg_out(s);
        break;
    }

    case N8XX_PHASE_CMD: {
        uint32_t n = count;
        if (s->cdb_len + n > SIMH_53C8XX_CDB_BUF_SZ)
            n = SIMH_53C8XX_CDB_BUF_SZ - s->cdb_len;
        if (n > 0u && !dma_read_any(s, buf_addr, s->cdb + s->cdb_len, n)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        s->cdb_len += n;
        reg_wr32(s, N8XX_DNAD, buf_addr + n);
        reg_wr24(s, N8XX_DBC, count - n);
        if (s->cdb_len > 0u && s->cdb_len >= scsi_cdb_length(s->cdb[0])) {
            execute_active_cdb(s);
            s->cdb_len = 0u;
        }
        break;
    }

    case N8XX_PHASE_DATA_IN: {
        uint32_t rem = (s->data_pos < s->data_len) ? (s->data_len - s->data_pos) : 0u;
        uint32_t n = (count < rem) ? count : rem;
        if (n > 0u && !dma_write_any(s, buf_addr, s->data_buf + s->data_pos, n)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        s->data_pos += n;
        reg_wr32(s, N8XX_DNAD, buf_addr + n);
        reg_wr24(s, N8XX_DBC, count - n);
        if (n < count) {
            /* Short transfer (P1-9): enter STATUS, leave DSP at instruction, raise SIST0.MA. */
            s->phase = N8XX_PHASE_STATUS;
            sync_phase_regs(s);
            raise_sist0(s, N8XX_SIST0_MA, true);
            return;
        }
        if (s->data_pos >= s->data_len) {
            s->phase = N8XX_PHASE_STATUS;
            sync_phase_regs(s);
        }
        break;
    }

    case N8XX_PHASE_DATA_OUT: {
        uint32_t rem = (s->data_pos < s->data_len) ? (s->data_len - s->data_pos) : 0u;
        uint32_t n = (count < rem) ? count : rem;
        if (n > 0u && !dma_read_any(s, buf_addr, s->data_buf + s->data_pos, n)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        s->data_pos += n;
        reg_wr32(s, N8XX_DNAD, buf_addr + n);
        reg_wr24(s, N8XX_DBC, count - n);
        if (n < count) {
            /* Short DATA_OUT transfer (P1-9): enter STATUS, leave DSP, raise SIST0.MA. */
            if (s->cmd_pending_write && s->active_target >= 0) {
                SIMH_SCSI_DEV *dev = s->bus.targets[s->active_target];
                int rc = simh_proto_scsi_commit_write(dev, s->write_offset, s->write_len, s->data_buf);
                s->cmd_pending_write = false;
                if (rc != 0 && dev) {
                    dev->sense_key = 0x03u;
                    dev->sense_asc = 0x0Cu;
                    s->status_byte = 0x02u;
                }
            }
            s->phase = N8XX_PHASE_STATUS;
            sync_phase_regs(s);
            raise_sist0(s, N8XX_SIST0_MA, true);
            return;
        }
        if (s->data_pos >= s->data_len) {
            if (s->cmd_pending_write && s->active_target >= 0) {
                SIMH_SCSI_DEV *dev = s->bus.targets[s->active_target];
                int rc = simh_proto_scsi_commit_write(dev, s->write_offset, s->write_len, s->data_buf);
                s->cmd_pending_write = false;
                if (rc != 0 && dev) {
                    dev->sense_key = 0x03u;
                    dev->sense_asc = 0x0Cu;
                    s->status_byte = 0x02u;
                }
            }
            s->phase = N8XX_PHASE_STATUS;
            sync_phase_regs(s);
        }
        break;
    }

    case N8XX_PHASE_STATUS: {
        uint8_t st = s->status_byte;
        uint8_t cc = 0x00u; /* COMMAND COMPLETE */
        if (count > 0u && !dma_write_any(s, buf_addr, &st, 1u)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        s->regs[N8XX_SFBR] = st;
        reg_wr32(s, N8XX_DNAD, buf_addr + (count > 0u ? 1u : 0u));
        reg_wr24(s, N8XX_DBC, count > 0u ? (count - 1u) : 0u);
        s->post_msg_in_to_cmd = false;
        s->post_msg_in_to_status = false;
        queue_msg_in(s, &cc, 1u);
        break;
    }

    case N8XX_PHASE_MSG_IN: {
        uint32_t rem = (s->msg_in_pos < s->msg_in_len) ? (s->msg_in_len - s->msg_in_pos) : 0u;
        uint32_t n = (count < rem) ? count : rem;
        if (n > 0u) {
            if (!dma_write_any(s, buf_addr, s->msg_in + s->msg_in_pos, n)) {
                raise_dstat(s, N8XX_DSTAT_BF, true);
                return;
            }
            /* [SYM53C875] §4.1: latch first received byte of MSG_IN move into SFBR
             * (Solaris 9 glm reads 3-byte SDTR payload [0x01, per, off] in one MOVE
             * and immediately tests IF 0x01 to dispatch INT_MSG_SDTR). */
            s->regs[N8XX_SFBR] = s->msg_in[s->msg_in_pos];
        }
        s->msg_in_pos += n;
        reg_wr32(s, N8XX_DNAD, buf_addr + n);
        reg_wr24(s, N8XX_DBC, count - n);
        if (s->msg_in_pos >= s->msg_in_len) {
            s->msg_in_pos = 0u;
            s->msg_in_len = 0u;
            if (s->post_msg_in_to_cmd) {
                s->post_msg_in_to_cmd = false;
                s->phase = N8XX_PHASE_CMD;
                sync_phase_regs(s);
            } else if (s->post_msg_in_to_status) {
                s->post_msg_in_to_status = false;
                s->phase = N8XX_PHASE_STATUS;
                sync_phase_regs(s);
            } else {
                /* Wait for explicit WAIT DISCONNECT (leave target in bus-free-pending) */
                s->phase = N8XX_PHASE_BUS_FREE;
                sync_phase_regs(s);
            }
        }
        break;
    }

    default:
        raise_dstat(s, N8XX_DSTAT_IID, true);
        return;
    }

    reg_wr32(s, N8XX_DSP, dsp + 8u);
}

static void exec_rmw(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd)
{
    /* [SYM53C875] §4.4 Register Move & Read-Modify-Write (dcmd[31:29] == 011) */
    uint32_t mode = (dcmd >> 27) & 3u;
    uint32_t op   = (dcmd >> 24) & 7u;
    uint32_t reg  = (dcmd >> 16) & 0x7Fu;
    uint8_t  imm  = (uint8_t)((dcmd >> 8) & 0xFFu);
    bool use_sfbr = ((dcmd >> 23) & 1u) != 0u;
    uint8_t  data = use_sfbr ? s->regs[N8XX_SFBR] : imm;
    uint8_t  src, res;

    /* [SYM53C875] §4.4: mode 1 (0x68..0x6F, e.g. 0x6A)=SFBR->reg, mode 2 (0x70..0x77, e.g. 0x72)=reg->SFBR, mode 3 (0x78..0x7F)=RMW reg. */
    if (mode == 1u) {
        src = s->regs[N8XX_SFBR];
    } else {
        src = simh_53c8xx_read_byte(s, reg);
    }

    switch (op) {
    case 0: /* MOVE */
        res = (mode == 3u) ? data : src;
        break;
    case 1: /* SHL */
        res = (uint8_t)((src << 1) | (s->carry ? 1u : 0u));
        s->carry = (src & 0x80u) != 0u;
        break;
    case 2: /* OR */
        res = (uint8_t)(src | data);
        break;
    case 3: /* XOR */
        res = (uint8_t)(src ^ data);
        break;
    case 4: /* AND */
        res = (uint8_t)(src & data);
        break;
    case 5: /* SHR */
        res = (uint8_t)((src >> 1) | (s->carry ? 0x80u : 0u));
        s->carry = (src & 0x01u) != 0u;
        break;
    case 6: { /* ADD */
        uint32_t sum = (uint32_t)src + (uint32_t)data;
        s->carry = (sum > 0xFFu);
        res = (uint8_t)sum;
        break;
    }
    case 7: { /* ADDC */
        uint32_t sum = (uint32_t)src + (uint32_t)data + (s->carry ? 1u : 0u);
        s->carry = (sum > 0xFFu);
        res = (uint8_t)sum;
        break;
    }
    default:
        res = src;
        break;
    }

    if (mode == 3u || mode == 1u)
        simh_53c8xx_write_byte(s, reg, res);
    else
        s->regs[N8XX_SFBR] = res;

    reg_wr32(s, N8XX_DSP, dsp + 8u);
}

static void exec_io(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd, uint32_t addr)
{
    uint32_t opc = (dcmd >> 27) & 7u;

    if (opc >= 4u) {
        /* 011xxxxx (Wait: 011xxxxx has dcmd[29]==1, checked by caller) */
        exec_rmw(s, dsp, dcmd);
        return;
    }

    switch (opc) {
    case 0: { /* SELECT / SELECT WITH ATN ([SYM53C875] §4.3) */
        bool table_ind = ((dcmd >> 25) & 1u) != 0u; /* bit 25 = FROM DSA table */
        bool with_atn  = ((dcmd >> 24) & 1u) != 0u; /* bit 24 = WITH ATN */
        uint32_t tid   = (dcmd >> 16) & 0x0Fu;
        uint32_t my_id = s->regs[N8XX_SCID] & 0x0Fu;

        if (table_ind) {
            uint32_t dsa = reg_rd32(s, N8XX_DSA);
            int32_t disp = ((int32_t)((dcmd & 0x00FFFFFFu) << 8)) >> 8;
            uint8_t tbl[4];
            if (!dma_read_any(s, dsa + (uint32_t)disp, tbl, 4u)) {
                raise_dstat(s, N8XX_DSTAT_BF, true);
                return;
            }
            /* [SYM53C875] §4.3: tbl[3]=SCNTL3, tbl[2]=target ID, tbl[1]=SXFER, tbl[0]=rsvd */
            s->regs[N8XX_SCNTL3] = tbl[3];
            tid = tbl[2] & 0x0Fu;
            s->regs[N8XX_SXFER] = tbl[1];
        }

        s->stat_selects++;
        if (tid >= SIMH_53C8XX_MAX_TARGETS || tid == my_id ||
            !s->bus.targets[tid] || !s->bus.targets[tid]->present) {
            disconnect_target(s);
            reg_wr32(s, N8XX_DSP, dsp + 8u);
            raise_sist1(s, N8XX_SIST1_STO, true);
            return;
        }

        s->active_target = (int)tid;
        s->active_lun = 0u;
        s->cdb_len = 0u;
        s->msg_out_len = 0u;
        s->msg_in_pos = 0u;
        s->msg_in_len = 0u;
        s->data_pos = 0u;
        s->data_len = 0u;
        s->cmd_pending_write = false;
        s->post_msg_in_to_cmd = false;
        s->post_msg_in_to_status = false;
        s->regs[N8XX_SDID] = (uint8_t)tid;
        s->regs[N8XX_SSID] = (uint8_t)(0x80u | tid);
        s->regs[N8XX_SCNTL1] |= N8XX_SCNTL1_CON;
        s->regs[N8XX_ISTAT] |= N8XX_ISTAT_CON;
        if (with_atn)
            s->regs[N8XX_SOCL] |= 0x08u;
        s->phase = (with_atn || (s->regs[N8XX_SOCL] & 0x08u))
            ? N8XX_PHASE_MSG_OUT
            : N8XX_PHASE_CMD;
        sync_phase_regs(s);
        if (s->trace) {
            fprintf(stderr, "[53C875 ch%d] SELECT tid=%u atn=%u -> phase=%u\n",
                    s->channel_id, tid, with_atn ? 1u : 0u, s->phase);
        }
        reg_wr32(s, N8XX_DSP, dsp + 8u);
        break;
    }

    case 1: /* WAIT DISCONNECT */
        disconnect_target(s);
        reg_wr32(s, N8XX_DSP, dsp + 8u);
        break;

    case 2: { /* WAIT RESELECT ([SYM53C875] §4.3: bit 26 = REL, sign-extend 24-bit P2-18) */
        uint32_t alt = (dcmd & 0x04000000u)
            ? (dsp + 8u + (uint32_t)(((int32_t)(addr << 8)) >> 8))
            : addr;
        if (s->regs[N8XX_ISTAT] & N8XX_ISTAT_SIGP) {
            s->regs[N8XX_ISTAT] &= (uint8_t)~N8XX_ISTAT_SIGP;
            s->waiting_reselect = false;
            reg_wr32(s, N8XX_DSP, alt);
        } else {
            reg_wr32(s, N8XX_DNAD, alt);
            reg_wr32(s, N8XX_DSP, dsp + 8u);
            s->waiting_reselect = true;
            s->scripts_running = false;
        }
        break;
    }

    case 3: /* SET */
        if (dcmd & 0x00000008u) s->regs[N8XX_SOCL] |= 0x08u; /* ATN */
        if (dcmd & 0x00000040u) s->regs[N8XX_SOCL] |= 0x40u; /* ACK */
        if (dcmd & 0x00000200u) s->regs[N8XX_SCNTL0] |= 0x01u; /* TARGET */
        if (dcmd & 0x00000400u) s->carry = true;
        reg_wr32(s, N8XX_DSP, dsp + 8u);
        break;

    default:
        raise_dstat(s, N8XX_DSTAT_IID, true);
        break;
    }
}

static void exec_io_clear(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd)
{
    if (dcmd & 0x00000008u) s->regs[N8XX_SOCL] &= (uint8_t)~0x08u; /* ATN */
    if (dcmd & 0x00000040u) s->regs[N8XX_SOCL] &= (uint8_t)~0x40u; /* ACK */
    if (dcmd & 0x00000200u) s->regs[N8XX_SCNTL0] &= (uint8_t)~0x01u; /* TARGET */
    if (dcmd & 0x00000400u) s->carry = false;
    reg_wr32(s, N8XX_DSP, dsp + 8u);
}

static void exec_tc(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd, uint32_t addr)
{
    /* [SYM53C875] §4.5 Transfer Control (JUMP, CALL, RETURN, INT, INTFLY) */
    uint32_t opc = (dcmd >> 27) & 7u;
    bool cond_sense = ((dcmd & 0x00080000u) != 0u);
    bool chk_data   = ((dcmd & 0x00040000u) != 0u);
    bool chk_phase  = ((dcmd & 0x00020000u) != 0u);
    bool chk_carry  = ((dcmd & 0x00200000u) != 0u);
    bool is_rel     = ((dcmd & 0x00800000u) != 0u);
    bool intfly     = ((dcmd & 0x00100000u) != 0u) && (opc == 3u);
    uint32_t target = is_rel ? (dsp + 8u + (uint32_t)(((int32_t)(addr << 8)) >> 8)) : addr;
    bool match = true;
    bool taken;

    if (chk_phase) {
        uint32_t want = (dcmd >> 24) & 7u;
        if (s->phase != want)
            match = false;
    }
    if (chk_data) {
        uint8_t mask = (uint8_t)((dcmd >> 8) & 0xFFu); /* active-low mask */
        uint8_t want = (uint8_t)(dcmd & 0xFFu);
        if (((s->regs[N8XX_SFBR] ^ want) & (uint8_t)~mask) != 0u)
            match = false;
    }
    if (chk_carry) {
        if (!s->carry)
            match = false;
    }
    taken = (match == cond_sense);

    if (!taken) {
        reg_wr32(s, N8XX_DSP, dsp + 8u);
        return;
    }

    switch (opc) {
    case 0: /* JUMP */
        reg_wr32(s, N8XX_DSP, target);
        break;
    case 1: /* CALL */
        reg_wr32(s, N8XX_TEMP, dsp + 8u);
        reg_wr32(s, N8XX_DSP, target);
        break;
    case 2: /* RETURN */
        reg_wr32(s, N8XX_DSP, reg_rd32(s, N8XX_TEMP));
        break;
    case 3: /* INT / INTFLY */
        reg_wr32(s, N8XX_DSPS, addr);
        reg_wr32(s, N8XX_DSP, dsp + 8u);
        if (intfly) {
            s->regs[N8XX_ISTAT] |= N8XX_ISTAT_INTF;
            update_irq(s);
        } else {
            raise_dstat(s, N8XX_DSTAT_SIR, true);
        }
        break;
    default:
        raise_dstat(s, N8XX_DSTAT_IID, true);
        break;
    }
}

static void exec_mem_move(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd, uint32_t src)
{
    uint32_t len = dcmd & 0x00FFFFFFu;
    uint8_t dst_raw[4];
    uint32_t dst, done = 0u;
    uint8_t tmp[4096];

    if (!dma_read_any(s, dsp + 8u, dst_raw, 4u)) {
        raise_dstat(s, N8XX_DSTAT_BF, true);
        return;
    }
    dst = u32_from_le(dst_raw);
    while (done < len) {
        uint32_t chunk = len - done;
        if (chunk > (uint32_t)sizeof(tmp))
            chunk = (uint32_t)sizeof(tmp);
        if (!dma_read_any(s, src + done, tmp, chunk) ||
            !dma_write_any(s, dst + done, tmp, chunk)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        done += chunk;
    }
    reg_wr32(s, N8XX_DSP, dsp + 12u);
}

static void exec_load_store(SIMH_53C8XX *s, uint32_t dsp, uint32_t dcmd, uint32_t addr)
{
    /* [SYM53C875] §4.6 Load/Store:
     *   bit 28 (0x10): DSA-relative (0xF1/F2/F5/F6 vs abs 0xE1/E2/E5/E6)
     *   bit 26 (0x04): no-flush
     *   bits 25:24:    01 = LOAD (mem -> reg), 10 = STORE (reg -> mem) */
    bool dsa_rel = ((dcmd >> 28) & 1u) != 0u;
    bool is_load = (((dcmd >> 24) & 3u) == 1u);
    uint32_t reg = (dcmd >> 16) & 0x7Fu;
    uint32_t cnt = dcmd & 0x0000FFFFu;
    uint32_t mem_addr = addr;
    uint8_t buf[128];
    uint32_t i;

    if (dsa_rel) {
        int32_t disp = ((int32_t)(addr << 8)) >> 8; /* sign-extend 24-bit displacement */
        mem_addr = reg_rd32(s, N8XX_DSA) + (uint32_t)disp;
    }
    if (cnt > (uint32_t)sizeof(buf) || reg + cnt > SIMH_53C8XX_REG_SIZE) {
        raise_dstat(s, N8XX_DSTAT_IID, true);
        return;
    }

    if (is_load) {
        if (!dma_read_any(s, mem_addr, buf, cnt)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
        /* Write raw register bytes directly so LOAD to DSP does not recurse */
        for (i = 0u; i < cnt; i++)
            s->regs[reg + i] = buf[i];
    } else {
        for (i = 0u; i < cnt; i++)
            buf[i] = simh_53c8xx_read_byte(s, reg + i);
        if (!dma_write_any(s, mem_addr, buf, cnt)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            return;
        }
    }
    reg_wr32(s, N8XX_DSP, dsp + 8u);
}

void simh_53c8xx_run_scripts(SIMH_53C8XX *s, uint32_t max_steps)
{
    uint32_t step;
    if (!s || !s->data_buf || s->waiting_reselect)
        return;
    if (max_steps == 0u)
        max_steps = SIMH_53C8XX_MAX_STEPS;

    for (step = 0u; step < max_steps && s->scripts_running; step++) {
        uint32_t dsp = reg_rd32(s, N8XX_DSP);
        uint8_t inst[8];
        uint32_t dcmd, addr, top;

        if (!dma_read_any(s, dsp, inst, 8u)) {
            raise_dstat(s, N8XX_DSTAT_BF, true);
            break;
        }
        dcmd = u32_from_le(inst);
        addr = u32_from_le(inst + 4u);
        s->stat_scripts_insns++;

        if (s->trace && s->stat_scripts_insns <= 400u) {
            fprintf(stderr, "[53C875 ch%d] DSP=0x%08x dcmd=0x%08x addr=0x%08x ph=%u t=%d\n",
                    s->channel_id, dsp, dcmd, addr, s->phase, s->active_target);
        }

        top = (dcmd >> 30) & 3u;
        if (top == 0u) {
            exec_block_move(s, dsp, dcmd, addr);
        } else if (top == 1u) {
            /* [SYM53C875] §4.3-4.4: 0x40..0x5F = I/O, 0x60..0x67 = CLEAR, 0x68..0x7F = RMW */
            uint32_t opc = (dcmd >> 27) & 7u;
            if (opc == 4u) {
                exec_io_clear(s, dsp, dcmd);
            } else if (opc >= 5u) {
                exec_rmw(s, dsp, dcmd);
            } else {
                exec_io(s, dsp, dcmd, addr);
            }
        } else if (top == 2u) {
            exec_tc(s, dsp, dcmd, addr);
        } else {
            uint8_t op8 = (uint8_t)(dcmd >> 24);
            if ((op8 & 0xFEu) == 0xC0u) { /* 0xC0 flush & 0xC1 no-flush MEMORY MOVE (P2-19) */
                exec_mem_move(s, dsp, dcmd, addr);
            } else if ((op8 & 0xE8u) == 0xE0u && ((op8 & 3u) == 1u || (op8 & 3u) == 2u)) {
                exec_load_store(s, dsp, dcmd, addr);
            } else {
                raise_dstat(s, N8XX_DSTAT_IID, true);
            }
        }

        if ((s->regs[N8XX_DCNTL] & N8XX_DCNTL_SSM) && s->scripts_running) {
            raise_dstat(s, N8XX_DSTAT_SSI, true);
            break;
        }
    }
}