/* ultra5_sbus.inc: Clean-room Sun SysIO (STP2220), Z8530 ESCC, ESP/FAS366 SCSI,
   SBus HME/LANCE glue for Sun Ultra 1 / 1E / 2 (SPARC_BUS_SBUS)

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
     [US12]       UltraSPARC User's Manual (Sun Microsystems, Part No. 802-7220-02)
     [Z8530]      Zilog Z8530/Z85C30 ESCC Technical Manual
     [FAS366]     QLogic FAS366 / NCR 53C9X SCSI Controller Data Sheet
     [STP2002QFP] Sun STP2002QFP Happy Meal Ethernet User's Manual
     [NETBSD-SPARC64] / [OPENBSD-SPARC64]: factual register/INO cross-reference only.
*/

#if SPARC_MACH_BUS == SPARC_BUS_SBUS

/*
 * [US12] SysIO onboard interrupt numbers (mapped into sabre.imr[0x20..0x2F]).
 * On STP2220, Solaris 8 writes the zs0 IMR/ICR at offsets 0x3028/0x3828 while
 * using INO 0x28 (vector 0x7e8) in the OFW tree and interrupt delivery.
 */
#define SBUS_INO_SCSI       0x20u
#define SBUS_INO_ETH        0x21u
#define SBUS_INO_ZS         0x28u

/* ==================== Zilog Z8530 Dual ESCC (zs@f,1100000) ==================== */
/* [Z8530] Channel B at +0x00/+0x02, Channel A (ttya) at +0x04/+0x06 */
static struct {
    uint8 reg_ptr[2];   /* 0=B, 1=A */
    uint8 wr[2][16];
    t_bool tx_irq_pend;
    t_bool ch1_wr1_written;
} sbus_zs;

void sbus_zs_update_irq(void)
{
    /*
     * Workaround for Solaris 8 sun4u zs console attach on Ultra 1/1E/2:
     * zs_attach resets the Z8530 with WR9=0xC0, enables MIE (WR9=0x09), and
     * begins console TX/RX without explicitly writing WR1 before zsa_open.
     * Treat Ch A TX/RX interrupts as enabled until WR1 is explicitly written.
     */
    t_bool mie = (sbus_zs.wr[1][9] & 0x08u) != 0;
    t_bool rx_ie = ((sbus_zs.wr[1][1] & 0x18u) != 0) || !sbus_zs.ch1_wr1_written;
    t_bool tx_ie = ((sbus_zs.wr[1][1] & 0x02u) != 0) || !sbus_zs.ch1_wr1_written;
    t_bool level = mie && ((rx_ie && se_rx_cnt > 0u) || (tx_ie && sbus_zs.tx_irq_pend));
    if (getenv("SPARC_ZS_TRACE") && strcmp(getenv("SPARC_ZS_TRACE"), "2") != 0)
        fprintf(stderr, "[ZS] IRQ mie=%d rx_ie=%d tx_ie=%d tx_p=%d -> lvl=%d imr=0x%llx icr=0x%llx pstate=0x%x pil=%u irx=0x%llx\n",
                (int)mie, (int)rx_ie, (int)tx_ie, (int)sbus_zs.tx_irq_pend, (int)level,
                (unsigned long long)sabre.imr[SBUS_INO_ZS], (unsigned long long)sabre.icr[SBUS_INO_ZS],
                sparc_cpu.pstate, sparc_cpu.pil, (unsigned long long)sparc_cpu.intr_rx_reg);
    ultra5_set_irq(SBUS_INO_ZS, level);
}

static uint8 sbus_zs_read(uint32 off)
{
    uint32 ch = (off & 4u) ? 1u : 0u; /* 1 = A (ttya), 0 = B (ttyb) */
    t_bool is_data = (off & 2u) != 0u;
    uint8 res = 0u;

    if (is_data) {
        if (ch == 1u) {
            res = se_pop_rx();
            sbus_zs_update_irq();
        }
        return res;
    }

    {
        uint8 reg = sbus_zs.reg_ptr[ch] & 0x0Fu;
        static uint32 zs_rd_cnt = 0u;
        sbus_zs.reg_ptr[ch] = 0u;
        switch (reg) {
        case 0: /* RR0: TX empty (0x04), CTS (0x20), DCD (0x08), EOM (0x40), RX avail (0x01) */
            res = 0x6Cu;
            if (ch == 1u && se_rx_cnt > 0u)
                res |= 0x01u;
            break;
        case 1: /* RR1: All Sent (0x01) */
            res = 0x01u;
            break;
        case 2: /* [Z8530] RR2: Interrupt vector (Ch B includes status when VIS=1) */
            res = sbus_zs.wr[1][2];
            if (ch == 0u && (sbus_zs.wr[1][9] & 0x01u)) {
                t_bool rx_ie = ((sbus_zs.wr[1][1] & 0x18u) != 0) || !sbus_zs.ch1_wr1_written;
                t_bool tx_ie = ((sbus_zs.wr[1][1] & 0x02u) != 0) || !sbus_zs.ch1_wr1_written;
                uint8 code = 0x03u; /* no interrupt pending */
                if (rx_ie && se_rx_cnt > 0u)
                    code = 0x06u;   /* Ch A RX char available */
                else if (tx_ie && sbus_zs.tx_irq_pend)
                    code = 0x04u;   /* Ch A TX buffer empty */
                if (sbus_zs.wr[1][9] & 0x10u) {
                    /* Status High: bits 6:4 are bit-reversed code */
                    uint8 rev = (uint8)(((code & 1u) << 2) | (code & 2u) | ((code >> 2) & 1u));
                    res = (uint8)((res & ~0x70u) | (rev << 4));
                } else {
                    /* Status Low: bits 3:1 */
                    res = (uint8)((res & ~0x0Eu) | (code << 1));
                }
            }
            break;
        case 3: /* RR3: Interrupt Pending (valid on Channel A) */
            if (ch == 1u) {
                if (se_rx_cnt > 0u && ((sbus_zs.wr[1][1] & 0x18u) || !sbus_zs.ch1_wr1_written))
                    res |= 0x20u; /* Ch A RX IP */
                if (sbus_zs.tx_irq_pend && ((sbus_zs.wr[1][1] & 0x02u) || !sbus_zs.ch1_wr1_written))
                    res |= 0x10u; /* Ch A TX IP */
            }
            break;
        case 10: /* RR10: Misc status */
            res = 0x00u;
            break;
        case 12: /* RR12: BRG low */
            res = sbus_zs.wr[ch][12];
            break;
        case 13: /* RR13: BRG high */
            res = sbus_zs.wr[ch][13];
            break;
        case 15: /* RR15: Ext/Status IE */
            res = sbus_zs.wr[ch][15];
            break;
        default:
            res = 0x00u;
            break;
        }
        if (getenv("SPARC_ZS_TRACE") && (zs_rd_cnt < 60u || strcmp(getenv("SPARC_ZS_TRACE"), "2") == 0)) {
            zs_rd_cnt++;
            fprintf(stderr, "[ZS] RD ch=%u r=%u -> 0x%02x pc=0x%llx\n",
                    ch, reg, res, (unsigned long long)sparc_cpu.pc);
        }
    }
    return res;
}

static void sbus_zs_write(uint32 off, uint8 val)
{
    uint32 ch = (off & 4u) ? 1u : 0u; /* 1 = A (ttya), 0 = B (ttyb) */
    t_bool is_data = (off & 2u) != 0u;

    if (is_data) {
        if (getenv("SPARC_ZS_TRACE"))
            fprintf(stderr, "[ZS] TX ch=%u '0x%02x' wr1_1=0x%02x wr1_9=0x%02x pc=0x%llx\n",
                    ch, val, sbus_zs.wr[ch][1], sbus_zs.wr[ch][9], (unsigned long long)sparc_cpu.pc);
        if (ch == 1u) {
            sim_putchar(val);
            sbus_zs.tx_irq_pend = TRUE;
            sbus_zs_update_irq();
        }
        return;
    }

    if (sbus_zs.reg_ptr[ch] == 0u) {
        uint8 cmd = (uint8)(val & 0x38u);
        static uint32 zs_w0_cnt = 0u;
        sbus_zs.wr[ch][0] = val;
        if (getenv("SPARC_ZS_TRACE") && zs_w0_cnt < 60u && (val & 0x38u)) {
            zs_w0_cnt++;
            fprintf(stderr, "[ZS] WR0 ch=%u val=0x%02x\n", ch, val);
        }
        if (cmd == 0x28u) { /* Reset TX Int Pending */
            if (ch == 1u)
                sbus_zs.tx_irq_pend = FALSE;
            sbus_zs_update_irq();
        } else if (cmd == 0x38u) { /* Reset Highest IUS */
            sbus_zs_update_irq();
        }
        sbus_zs.reg_ptr[ch] = (uint8)(val & 0x07u);
        if ((val & 0x38u) == 0x08u) /* Point High */
            sbus_zs.reg_ptr[ch] |= 0x08u;
    } else {
        uint8 reg = sbus_zs.reg_ptr[ch] & 0x0Fu;
        uint8 old = sbus_zs.wr[ch][reg];
        sbus_zs.reg_ptr[ch] = 0u;
        sbus_zs.wr[ch][reg] = val;
        if (getenv("SPARC_ZS_TRACE"))
            fprintf(stderr, "[ZS] WR ch=%u r=%u val=0x%02x\n", ch, reg, val);
        if (reg == 2u || reg == 9u) {
            /* [Z8530] WR2 (vector) and WR9 (master interrupt/reset) are shared across A/B */
            sbus_zs.wr[0][reg] = val;
            sbus_zs.wr[1][reg] = val;
        }
        if (reg == 1u && ch == 1u) {
            sbus_zs.ch1_wr1_written = TRUE;
            if ((val & 0x02u) && !(old & 0x02u))
                sbus_zs.tx_irq_pend = TRUE;
        }
        if (reg == 9u && (val & 0xC0u) == 0xC0u) {
            memset(&sbus_zs, 0, sizeof(sbus_zs));
            ultra5_set_irq(SBUS_INO_ZS, FALSE);
            return;
        }
        sbus_zs_update_irq();
    }
}

/* ==================== NCR 53C9X / QLogic FAS366 (SUNW,esp / SUNW,fas) ==================== */
/* [FAS366] Clean-room SCSI-2 initiator backed by ultra5_ide_* (target 0=ide0, target 6=ide2) */

#define ESP_STAT_TC         0x10u
#define ESP_STAT_INT        0x80u
#define ESP_PHASE_DATA_OUT  0x00u
#define ESP_PHASE_DATA_IN   0x01u
#define ESP_PHASE_CMD       0x02u
#define ESP_PHASE_STAT      0x03u
#define ESP_PHASE_MSG_OUT   0x06u
#define ESP_PHASE_MSG_IN    0x07u

#define ESP_INT_SEL         0x01u
#define ESP_INT_SEL_ATN     0x02u
#define ESP_INT_FCMP        0x08u
#define ESP_INT_BSERV       0x10u
#define ESP_INT_DISCON      0x20u
#define ESP_INT_RESET       0x80u

#define ESP_DMA_INT_PEND    0x00000001u
#define ESP_DMA_INT_EN      0x00000010u
#define ESP_DMA_WRITE       0x00000100u /* 1 = device -> memory */
#define ESP_DMA_EN          0x00000200u
#define ESP_DMA_TC          0x04000000u

static struct {
    /* DMA2 registers */
    uint32 dma_csr;
    uint32 dma_addr;
    uint32 dma_bc;
    uint32 dma_test;

    /* ESP/FAS registers */
    uint32 tcount;
    uint8  cmd;
    uint8  stat;
    uint8  intr;
    uint8  step;
    uint8  busid;
    uint8  timeout;
    uint8  synctp;
    uint8  syncof;
    uint8  conf1;
    uint8  conf2;
    uint8  conf3;
    uint8  conf4;
    uint8  clkf;

    /* FIFO */
    uint8  fifo[16];
    uint32 fifo_cnt;

    /* SCSI target state */
    uint8  phase;
    uint8  status_byte;
    uint8  msg_byte;
    uint8  sense_key[16];
    uint8  sense_asc[16];
    uint8  sense_ascq[16];
    uint8  *data_buf;
    uint32 data_cap;
    uint32 data_len;
    uint32 data_pos;
    t_bool data_to_disk;
    t_uint64 write_lba;
    uint32 write_sec_cnt;
    uint32 write_unit;

    /* Deferred DMA command (Solaris fas writes CMD before DMA_BC/DMA_ADDR/EN_DMA) */
    uint8  pending_dma_op; /* 0=none, 1=SEL, 2=INFO_XFER */
    uint8  pending_cmd;
    uint8  pending_target;
    uint8  pending_lun;
    uint32 pending_skip;
    uint32 pending_len;
} sbus_esp;

static void sbus_esp_update_irq(void)
{
    t_bool pend = (sbus_esp.stat & ESP_STAT_INT) != 0u;
    if (pend)
        sbus_esp.dma_csr |= ESP_DMA_INT_PEND;
    else
        sbus_esp.dma_csr &= ~ESP_DMA_INT_PEND;
    ultra5_set_irq(SBUS_INO_SCSI, pend && ((sbus_esp.dma_csr & ESP_DMA_INT_EN) != 0u));
}

static void sbus_esp_raise(uint8 intr_bits, uint8 phase)
{
    sbus_esp.intr = intr_bits;
    sbus_esp.phase = phase;
    sbus_esp.stat = (uint8)((sbus_esp.stat & ESP_STAT_TC) | ESP_STAT_INT | (phase & 0x07u));
    sbus_esp_update_irq();
}

static void sbus_esp_fifo_clear(void)
{
    sbus_esp.fifo_cnt = 0u;
    memset(sbus_esp.fifo, 0, sizeof(sbus_esp.fifo));
}

static void sbus_esp_fifo_push(uint8 b)
{
    if (sbus_esp.fifo_cnt < sizeof(sbus_esp.fifo))
        sbus_esp.fifo[sbus_esp.fifo_cnt++] = b;
}

static uint8 sbus_esp_fifo_pop(void)
{
    uint8 b = 0u;
    if (sbus_esp.fifo_cnt > 0u) {
        b = sbus_esp.fifo[0];
        memmove(sbus_esp.fifo, sbus_esp.fifo + 1, sbus_esp.fifo_cnt - 1u);
        sbus_esp.fifo_cnt--;
    }
    return b;
}

static int sbus_esp_target_to_unit(uint8 target)
{
    if (target == 0u) return 0; /* sd0 -> ide0 */
    if (target == 6u) return 2; /* cdrom/sd6 -> ide2 */
    return -1;
}

static void sbus_esp_set_sense(uint8 target, uint8 key, uint8 asc, uint8 ascq)
{
    target &= 0x0Fu;
    sbus_esp.sense_key[target] = key;
    sbus_esp.sense_asc[target] = asc;
    sbus_esp.sense_ascq[target] = ascq;
}

static void sbus_esp_finish_cmd(uint8 status)
{
    sbus_esp.status_byte = status;
    sbus_esp.msg_byte = 0x00u; /* COMMAND COMPLETE */
    sbus_esp.step = 0x04u;
    sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_STAT);
}

static t_bool sbus_esp_ensure_buf(uint32 need)
{
    if (need < 65536u)
        need = 65536u;
    if (need > (16u * 1024u * 1024u)) /* [FAS366] 24-bit transfer counter cap */
        return FALSE;
    if (need > sbus_esp.data_cap) {
        uint8 *nbuf = (uint8 *)realloc(sbus_esp.data_buf, need);
        if (!nbuf)
            return FALSE;
        sbus_esp.data_buf = nbuf;
        sbus_esp.data_cap = need;
    }
    return TRUE;
}

static void sbus_esp_exec_cdb(uint8 target, const uint8 *cdb, uint32 cdb_len)
{
    int unit = sbus_esp_target_to_unit(target);
    t_bool attached = (unit >= 0) && ultra5_ide_is_attached(unit);
    t_bool is_cd = (unit >= 0) && ultra5_ide_is_cdrom(unit);
    uint8 op = cdb[0];
    uint8 lun = (uint8)(sbus_esp.pending_lun | ((cdb_len >= 2u) ? ((cdb[1] >> 5) & 0x07u) : 0u));

    sbus_esp.data_len = 0u;
    sbus_esp.data_pos = 0u;
    sbus_esp.data_to_disk = FALSE;

    if (!sbus_esp_ensure_buf(256u)) {
        sbus_esp_set_sense(target, 0x04u, 0x44u, 0x00u);
        sbus_esp_finish_cmd(0x02u);
        return;
    }

    if (!attached) {
        sbus_esp_set_sense(target, 0x05u, 0x25u, 0x00u);
        sbus_esp.step = 0x00u;
        sbus_esp_raise(ESP_INT_DISCON, ESP_PHASE_STAT);
        return;
    }

    if (lun != 0u) {
        if (op == 0x12u) { /* [SPC-3] §6.4.2: unsupported LUN returns PQ=011b, PDT=1Fh */
            uint32 alloc = (cdb_len >= 5u) ? cdb[4] : 36u;
            if (alloc > 96u) alloc = 96u;
            memset(sbus_esp.data_buf, 0, alloc < 36u ? 36u : alloc);
            sbus_esp.data_buf[0] = 0x7Fu;
            sbus_esp.data_buf[2] = 0x02u;
            sbus_esp.data_buf[3] = 0x02u;
            sbus_esp.data_buf[4] = (uint8)((alloc > 5u ? alloc : 36u) - 5u);
            sbus_esp.data_len = alloc;
            sbus_esp.step = 0x04u;
            sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
            return;
        }
        if (op == 0x03u) { /* REQUEST SENSE for unsupported LUN */
            uint32 alloc = (cdb_len >= 5u && cdb[4] > 0u) ? cdb[4] : 18u;
            if (alloc > 18u) alloc = 18u;
            memset(sbus_esp.data_buf, 0, 18u);
            sbus_esp.data_buf[0] = 0x70u;
            sbus_esp.data_buf[2] = 0x05u; /* ILLEGAL REQUEST */
            sbus_esp.data_buf[7] = 10u;
            sbus_esp.data_buf[12] = 0x25u; /* LOGICAL UNIT NOT SUPPORTED */
            sbus_esp.data_len = alloc;
            sbus_esp.step = 0x04u;
            sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
            return;
        }
        sbus_esp_set_sense(target, 0x05u, 0x25u, 0x00u);
        sbus_esp_finish_cmd(0x02u);
        return;
    }

    switch (op) {
    case 0x00: /* TEST UNIT READY */
    case 0x1B: /* START STOP UNIT */
    case 0x1E: /* PREVENT/ALLOW MEDIUM REMOVAL */
        sbus_esp_set_sense(target, 0x00u, 0x00u, 0x00u);
        sbus_esp_finish_cmd(0x00u);
        return;

    case 0x03: { /* REQUEST SENSE */
        uint32 alloc = (cdb_len >= 5u && cdb[4] > 0u) ? cdb[4] : 18u;
        if (alloc > 18u) alloc = 18u;
        memset(sbus_esp.data_buf, 0, 18u);
        sbus_esp.data_buf[0] = 0x70u;
        sbus_esp.data_buf[2] = sbus_esp.sense_key[target & 0x0Fu];
        sbus_esp.data_buf[7] = 10u;
        sbus_esp.data_buf[12] = sbus_esp.sense_asc[target & 0x0Fu];
        sbus_esp.data_buf[13] = sbus_esp.sense_ascq[target & 0x0Fu];
        sbus_esp.data_len = alloc;
        sbus_esp_set_sense(target, 0x00u, 0x00u, 0x00u);
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
        return;
    }

    case 0x12: { /* INQUIRY */
        uint32 alloc = (cdb_len >= 5u) ? cdb[4] : 36u;
        if (cdb[1] & 0x01u) { /* EVPD unsupported [SPC-3] §6.4.2 */
            sbus_esp_set_sense(target, 0x05u, 0x24u, 0x00u);
            sbus_esp_finish_cmd(0x02u);
            return;
        }
        if (alloc > 96u) alloc = 96u;
        memset(sbus_esp.data_buf, 0, alloc < 36u ? 36u : alloc);
        sbus_esp.data_buf[0] = is_cd ? 0x05u : 0x00u; /* CD-ROM or Direct-Access Disk */
        sbus_esp.data_buf[1] = is_cd ? 0x80u : 0x00u; /* Removable for CD-ROM */
        sbus_esp.data_buf[2] = 0x02u; /* SCSI-2 */
        sbus_esp.data_buf[3] = 0x02u; /* Response format 2 */
        sbus_esp.data_buf[4] = (uint8)((alloc > 5u ? alloc : 36u) - 5u);
        memcpy(sbus_esp.data_buf + 8,  "SUN     ", 8);
        if (is_cd)
            memcpy(sbus_esp.data_buf + 16, "CD-ROM XM-6201TA", 16);
        else
            memcpy(sbus_esp.data_buf + 16, "SIMH-NG DISK    ", 16);
        memcpy(sbus_esp.data_buf + 32, "1.00", 4);
        sbus_esp.data_len = alloc;
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
        return;
    }

    case 0x25: { /* READ CAPACITY (10) */
        uint32 secs512 = ultra5_ide_sector_count(unit);
        uint32 blk_sz = is_cd ? 2048u : 512u;
        uint32 last_lba = is_cd ? (secs512 / 4u) : secs512;
        if (last_lba > 0u) last_lba--;
        sbus_esp.data_buf[0] = (uint8)(last_lba >> 24);
        sbus_esp.data_buf[1] = (uint8)(last_lba >> 16);
        sbus_esp.data_buf[2] = (uint8)(last_lba >> 8);
        sbus_esp.data_buf[3] = (uint8)(last_lba);
        sbus_esp.data_buf[4] = (uint8)(blk_sz >> 24);
        sbus_esp.data_buf[5] = (uint8)(blk_sz >> 16);
        sbus_esp.data_buf[6] = (uint8)(blk_sz >> 8);
        sbus_esp.data_buf[7] = (uint8)(blk_sz);
        sbus_esp.data_len = 8u;
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
        return;
    }

    case 0x1A: { /* MODE SENSE (6) */
        uint32 alloc = (cdb_len >= 5u) ? cdb[4] : 4u;
        uint32 max_len = is_cd ? 4u : 24u;
        memset(sbus_esp.data_buf, 0, max_len);
        sbus_esp.data_buf[0] = (uint8)(max_len - 1u);
        sbus_esp.data_buf[2] = is_cd ? 0x80u : 0x00u; /* WP on CD */
        if (alloc > max_len) alloc = max_len;
        sbus_esp.data_len = alloc;
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
        return;
    }

    case 0x43: { /* READ TOC (CD-ROM) */
        uint32 secs = ultra5_ide_sector_count(unit) / 4u;
        uint32 alloc = ((uint32)cdb[7] << 8) | cdb[8];
        memset(sbus_esp.data_buf, 0, 20u);
        sbus_esp.data_buf[1] = 18u;
        sbus_esp.data_buf[2] = 1u;
        sbus_esp.data_buf[3] = 1u;
        sbus_esp.data_buf[5] = 0x14u;
        sbus_esp.data_buf[6] = 1u;
        sbus_esp.data_buf[13] = 0x14u;
        sbus_esp.data_buf[14] = 0xAAu;
        sbus_esp.data_buf[16] = (uint8)(secs >> 24);
        sbus_esp.data_buf[17] = (uint8)(secs >> 16);
        sbus_esp.data_buf[18] = (uint8)(secs >> 8);
        sbus_esp.data_buf[19] = (uint8)(secs);
        if (alloc > 20u) alloc = 20u;
        if (alloc == 0u) alloc = 20u;
        sbus_esp.data_len = alloc;
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
        return;
    }

    case 0x08: /* READ (6) */
    case 0x28: { /* READ (10) */
        t_uint64 lba;
        uint32 cnt;
        uint32 blk_sz = is_cd ? 2048u : 512u;
        uint32 bytes;
        if (op == 0x08) {
            lba = ((t_uint64)(cdb[1] & 0x1Fu) << 16) | ((t_uint64)cdb[2] << 8) | cdb[3];
            cnt = cdb[4] ? cdb[4] : 256u;
        } else {
            lba = ((t_uint64)cdb[2] << 24) | ((t_uint64)cdb[3] << 16) |
                  ((t_uint64)cdb[4] << 8) | cdb[5];
            cnt = ((uint32)cdb[7] << 8) | cdb[8];
        }
        bytes = cnt * blk_sz;
        if (getenv("SPARC_ESP_TRACE"))
            fprintf(stderr, "[ESP] READ tgt=%u is_cd=%d lba=0x%llx cnt=%u bytes=%u cap=%u\n",
                    target, (int)is_cd, (unsigned long long)lba, cnt, bytes, sbus_esp.data_cap);
        if (cnt == 0u || !sbus_esp_ensure_buf(bytes)) {
            if (getenv("SPARC_ESP_TRACE"))
                fprintf(stderr, "[ESP] READ OOB/ZERO!\n");
            sbus_esp_finish_cmd(0x00u);
            return;
        }
        {
            t_uint64 lba512 = is_cd ? (lba * 4ULL) : lba;
            uint32 cnt512 = is_cd ? (cnt * 4u) : cnt;
            if (!ultra5_ide_read_sectors(unit, lba512, cnt512, sbus_esp.data_buf)) {
                if (getenv("SPARC_ESP_TRACE"))
                    fprintf(stderr, "[ESP] READ FAIL lba512=0x%llx cnt512=%u\n",
                            (unsigned long long)lba512, cnt512);
                sbus_esp_set_sense(target, 0x03u, 0x11u, 0x00u);
                sbus_esp_finish_cmd(0x02u);
                return;
            }
        }
        sbus_esp.data_len = bytes;
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
        return;
    }

    case 0x0A: /* WRITE (6) */
    case 0x2A: { /* WRITE (10) */
        t_uint64 lba;
        uint32 cnt;
        uint32 blk_sz = is_cd ? 2048u : 512u;
        uint32 bytes;
        if (is_cd) {
            sbus_esp_set_sense(target, 0x07u, 0x27u, 0x00u);
            sbus_esp_finish_cmd(0x02u);
            return;
        }
        if (op == 0x0A) {
            lba = ((t_uint64)(cdb[1] & 0x1Fu) << 16) | ((t_uint64)cdb[2] << 8) | cdb[3];
            cnt = cdb[4] ? cdb[4] : 256u;
        } else {
            lba = ((t_uint64)cdb[2] << 24) | ((t_uint64)cdb[3] << 16) |
                  ((t_uint64)cdb[4] << 8) | cdb[5];
            cnt = ((uint32)cdb[7] << 8) | cdb[8];
        }
        bytes = cnt * blk_sz;
        if (cnt == 0u || !sbus_esp_ensure_buf(bytes)) {
            sbus_esp_finish_cmd(0x00u);
            return;
        }
        sbus_esp.data_to_disk = TRUE;
        sbus_esp.write_unit = (uint32)unit;
        sbus_esp.write_lba = lba;
        sbus_esp.write_sec_cnt = cnt;
        sbus_esp.data_len = bytes;
        sbus_esp.step = 0x04u;
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_OUT);
        return;
    }

    default:
        sbus_esp_set_sense(target, 0x05u, 0x20u, 0x00u); /* ILLEGAL REQUEST / invalid opcode */
        sbus_esp_finish_cmd(0x02u);
        return;
    }
}

static void sbus_esp_do_info_xfer(t_bool use_dma)
{
    uint32 xfer = sbus_esp.tcount;
    if (xfer == 0u) xfer = (use_dma && sbus_esp.dma_bc > 0u) ? sbus_esp.dma_bc : 65536u;
    sbus_esp.stat &= (uint8)~ESP_STAT_TC;

    if (sbus_esp.phase == ESP_PHASE_DATA_IN) {
        uint32 rem = sbus_esp.data_len - sbus_esp.data_pos;
        uint32 n = (xfer < rem) ? xfer : rem;
        if (use_dma && n > 0u) {
            ultra5_dma_copy_to_guest(sbus_esp.dma_addr, sbus_esp.data_buf + sbus_esp.data_pos, n);
            sbus_esp.dma_addr += n;
            sbus_esp.data_pos += n;
            sbus_esp.tcount = (xfer > n) ? (xfer - n) : 0u;
            if (sbus_esp.tcount == 0u) sbus_esp.stat |= ESP_STAT_TC;
        } else {
            uint32 i;
            for (i = 0; i < n && sbus_esp.fifo_cnt < sizeof(sbus_esp.fifo); i++) {
                sbus_esp_fifo_push(sbus_esp.data_buf[sbus_esp.data_pos++]);
            }
        }
        if (sbus_esp.data_pos >= sbus_esp.data_len)
            sbus_esp_finish_cmd(0x00u);
        else
            sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_IN);
    } else if (sbus_esp.phase == ESP_PHASE_DATA_OUT) {
        uint32 rem = sbus_esp.data_len - sbus_esp.data_pos;
        uint32 n = (xfer < rem) ? xfer : rem;
        if (use_dma && n > 0u) {
            ultra5_dma_copy_from_guest(sbus_esp.dma_addr, sbus_esp.data_buf + sbus_esp.data_pos, n);
            sbus_esp.dma_addr += n;
            sbus_esp.data_pos += n;
            sbus_esp.tcount = (xfer > n) ? (xfer - n) : 0u;
            if (sbus_esp.tcount == 0u) sbus_esp.stat |= ESP_STAT_TC;
        }
        if (sbus_esp.data_pos >= sbus_esp.data_len) {
            if (sbus_esp.data_to_disk) {
                ultra5_ide_write_sectors((int)sbus_esp.write_unit, sbus_esp.write_lba,
                                         sbus_esp.write_sec_cnt, sbus_esp.data_buf);
                sbus_esp.data_to_disk = FALSE;
            }
            sbus_esp_finish_cmd(0x00u);
        } else {
            sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_DATA_OUT);
        }
    } else if (sbus_esp.phase == ESP_PHASE_MSG_OUT) {
        /* [FAS366] Consume outbound message bytes (IDENTIFY / wide / sync) and enter CMD */
        if (use_dma && xfer > 0u) {
            uint8 msg0 = 0u;
            if (ultra5_dma_copy_from_guest(sbus_esp.dma_addr, &msg0, 1u) && (msg0 & 0x80u))
                sbus_esp.pending_lun = msg0 & 0x07u;
            sbus_esp.dma_addr += xfer;
            sbus_esp.tcount = 0u;
            sbus_esp.stat |= ESP_STAT_TC;
        } else {
            if (sbus_esp.fifo_cnt > 0u) {
                uint8 msg0 = sbus_esp.fifo[0];
                if (msg0 & 0x80u)
                    sbus_esp.pending_lun = msg0 & 0x07u;
            }
            sbus_esp_fifo_clear();
        }
        sbus_esp_raise(ESP_INT_BSERV, ESP_PHASE_CMD);
    } else if (sbus_esp.phase == ESP_PHASE_CMD) {
        uint8 cdb[16];
        uint32 n = 0u;
        memset(cdb, 0, sizeof(cdb));
        if (use_dma && xfer > 0u) {
            n = (xfer > 16u) ? 16u : xfer;
            (void)ultra5_dma_copy_from_guest(sbus_esp.dma_addr, cdb, n);
            sbus_esp.dma_addr += n;
            sbus_esp.tcount = (xfer > n) ? (xfer - n) : 0u;
            if (sbus_esp.tcount == 0u) sbus_esp.stat |= ESP_STAT_TC;
        } else {
            while (sbus_esp.fifo_cnt > 0u && n < 16u)
                cdb[n++] = sbus_esp_fifo_pop();
        }
        sbus_esp_exec_cdb(sbus_esp.pending_target, cdb, n);
    } else {
        sbus_esp_raise(ESP_INT_BSERV, sbus_esp.phase);
    }
}

static void sbus_esp_run_pending_dma(void)
{
    uint8 op = sbus_esp.pending_dma_op;
    if (op == 0u || !(sbus_esp.dma_csr & ESP_DMA_EN))
        return;
    sbus_esp.pending_dma_op = 0u;
    if (op == 1u) {
        uint8 cdb[16];
        uint32 cdb_len = 0u;
        uint32 n = sbus_esp.pending_len;
        uint32 skip = sbus_esp.pending_skip;
        uint8 target = sbus_esp.pending_target;
        t_bool dok = FALSE;
        t_uint64 dpa = 0;
        memset(cdb, 0, sizeof(cdb));
        if (n > 16u) n = 16u;
        if (n > 0u) {
            dok = ultra5_dma_copy_from_guest(sbus_esp.dma_addr, cdb, n);
            (void)ultra5_iommu_translate(sbus_esp.dma_addr, &dpa);
            if (getenv("SPARC_ESP_TRACE")) {
                fprintf(stderr, "[ESP] SEL-DMA addr=0x%08x pa=0x%llx ok=%d n=%u iommu=0x%llx tsb=0x%llx raw=[%02x %02x %02x %02x %02x %02x %02x]\n",
                        sbus_esp.dma_addr, (unsigned long long)dpa, (int)dok, n,
                        (unsigned long long)sabre.iommu_ctrl, (unsigned long long)sabre.tsb_base,
                        cdb[0], cdb[1], cdb[2], cdb[3], cdb[4], cdb[5], cdb[6]);
            }
            sbus_esp.dma_addr += n;
            sbus_esp.tcount = 0u;
            sbus_esp.stat |= ESP_STAT_TC;
            if (n > skip) {
                if (skip > 0u && (cdb[0] & 0x80u))
                    sbus_esp.pending_lun = cdb[0] & 0x07u;
                else
                    sbus_esp.pending_lun = 0u;
                memmove(cdb, cdb + skip, n - skip);
                cdb_len = n - skip;
            }
        }
        sbus_esp_exec_cdb(target, cdb, cdb_len);
        /* [FAS366] SELECT_WITH_ATN reports Function Complete alongside Bus Service */
        if (sbus_esp.step == 0x04u && (sbus_esp.intr & ESP_INT_BSERV))
            sbus_esp.intr |= ESP_INT_FCMP;
        if (getenv("SPARC_ESP_TRACE")) {
            fprintf(stderr, "[ESP] SEL cmd=0x%02x dma=1 tgt=%u len=%u cdb=[%02x %02x %02x %02x %02x %02x] stat=0x%02x intr=0x%02x\n",
                    sbus_esp.pending_cmd, target, cdb_len,
                    cdb[0], cdb[1], cdb[2], cdb[3], cdb[4], cdb[5],
                    sbus_esp.stat, sbus_esp.intr);
        }
    } else if (op == 2u) {
        sbus_esp_do_info_xfer(TRUE);
    } else if (op == 3u) {
        /* [FAS366] SELECT_WITH_ATN_STOP (0x43/0xC3): selection timeout or pause in MSG_OUT */
        uint8 target = sbus_esp.pending_target;
        int unit = sbus_esp_target_to_unit(target);
        t_bool attached = (unit >= 0) && ultra5_ide_is_attached(unit);
        if (!attached) {
            sbus_esp.step = 0x00u;
            sbus_esp_raise(ESP_INT_DISCON, ESP_PHASE_DATA_OUT);
        } else {
            if (sbus_esp.pending_len > 0u) {
                uint8 msg0 = 0u;
                if (ultra5_dma_copy_from_guest(sbus_esp.dma_addr, &msg0, 1u) && (msg0 & 0x80u))
                    sbus_esp.pending_lun = msg0 & 0x07u;
                sbus_esp.dma_addr += sbus_esp.pending_len;
                sbus_esp.tcount = 0u;
                sbus_esp.stat |= ESP_STAT_TC;
            }
            sbus_esp.step = 0x01u;
            sbus_esp_raise(ESP_INT_BSERV | ESP_INT_FCMP, ESP_PHASE_MSG_OUT);
        }
    }
}

static void sbus_esp_exec_cmd(uint8 cmd)
{
    t_bool use_dma = (cmd & 0x80u) != 0u;
    uint8 base = (uint8)(cmd & 0x7Fu);
    sbus_esp.cmd = cmd;
    if (getenv("SPARC_ESP_TRACE"))
        fprintf(stderr, "[ESP] CMD 0x%02x busid=%u tc=%u fifo=%u csr=0x%08x\n",
                cmd, sbus_esp.busid, sbus_esp.tcount, sbus_esp.fifo_cnt, sbus_esp.dma_csr);

    switch (base) {
    case 0x00: /* NOP */
        break;
    case 0x01: /* FLUSH FIFO */
        sbus_esp_fifo_clear();
        break;
    case 0x02: /* RESET CHIP */
        sbus_esp_fifo_clear();
        sbus_esp.stat = 0u;
        sbus_esp.intr = 0u;
        sbus_esp.tcount = 0u;
        sbus_esp.pending_dma_op = 0u;
        sbus_esp_update_irq();
        break;
    case 0x03: /* RESET SCSI BUS */
        sbus_esp_fifo_clear();
        sbus_esp.pending_dma_op = 0u;
        if (!(sbus_esp.conf1 & 0x40u))
            sbus_esp_raise(ESP_INT_RESET, ESP_PHASE_DATA_OUT);
        break;
    case 0x10: /* TRANSFER INFORMATION */
        if (use_dma && !(sbus_esp.dma_csr & ESP_DMA_EN)) {
            sbus_esp.pending_dma_op = 2u;
            sbus_esp.pending_cmd = cmd;
            break;
        }
        sbus_esp_do_info_xfer(use_dma);
        break;
    case 0x11: /* INITIATOR COMMAND COMPLETE */
        sbus_esp_fifo_clear();
        sbus_esp_fifo_push(sbus_esp.status_byte);
        sbus_esp_fifo_push(sbus_esp.msg_byte);
        sbus_esp_raise(ESP_INT_FCMP, ESP_PHASE_MSG_IN);
        break;
    case 0x12: /* MESSAGE ACCEPTED */
        sbus_esp_raise(ESP_INT_DISCON, ESP_PHASE_DATA_OUT);
        break;
    case 0x43: { /* SELECT WITH ATN AND STOP [FAS366] */
        uint8 target = sbus_esp.busid & 0x0Fu;
        int unit = sbus_esp_target_to_unit(target);
        t_bool attached = (unit >= 0) && ultra5_ide_is_attached(unit);
        sbus_esp.pending_target = target;
        sbus_esp.pending_lun = 0u;
        if (use_dma) {
            sbus_esp.pending_dma_op = 3u;
            sbus_esp.pending_cmd = cmd;
            sbus_esp.pending_len = sbus_esp.tcount;
            if (sbus_esp.dma_csr & ESP_DMA_EN)
                sbus_esp_run_pending_dma();
            break;
        }
        if (sbus_esp.fifo_cnt > 0u && (sbus_esp.fifo[0] & 0x80u))
            sbus_esp.pending_lun = sbus_esp.fifo[0] & 0x07u;
        sbus_esp_fifo_clear();
        if (!attached) {
            sbus_esp.step = 0x00u;
            sbus_esp_raise(ESP_INT_DISCON, ESP_PHASE_DATA_OUT);
        } else {
            sbus_esp.step = 0x01u;
            sbus_esp_raise(ESP_INT_BSERV | ESP_INT_FCMP, ESP_PHASE_MSG_OUT);
        }
        break;
    }
    case 0x41: /* SELECT WITHOUT ATN */
    case 0x42: /* SELECT WITH ATN */
    case 0x46: { /* SELECT WITH ATN3 */
        uint8 cdb[16];
        uint32 cdb_len = 0u;
        uint32 skip = (base == 0x41u) ? 0u : ((base == 0x46u) ? 3u : 1u);
        uint8 target = sbus_esp.busid & 0x0Fu;
        memset(cdb, 0, sizeof(cdb));
        if (use_dma) {
            /*
             * [FAS366] Solaris fas writes CMD (0xC2) before programming
             * DMA_BC/DMA_ADDR/DMA_CSR(EN_DMA). Defer execution until EN_DMA.
             */
            sbus_esp.pending_dma_op = 1u;
            sbus_esp.pending_cmd = cmd;
            sbus_esp.pending_target = target;
            sbus_esp.pending_skip = skip;
            sbus_esp.pending_len = sbus_esp.tcount;
            if (sbus_esp.dma_csr & ESP_DMA_EN)
                sbus_esp_run_pending_dma();
            break;
        }
        sbus_esp.pending_lun = 0u;
        if (skip > 0u && sbus_esp.fifo_cnt > 0u && (sbus_esp.fifo[0] & 0x80u))
            sbus_esp.pending_lun = sbus_esp.fifo[0] & 0x07u;
        while (sbus_esp.fifo_cnt > 0u && skip > 0u) {
            (void)sbus_esp_fifo_pop();
            skip--;
        }
        while (sbus_esp.fifo_cnt > 0u && cdb_len < 16u)
            cdb[cdb_len++] = sbus_esp_fifo_pop();
        sbus_esp_exec_cdb(target, cdb, cdb_len);
        /* [FAS366] SELECT_WITH_ATN reports Function Complete alongside Bus Service */
        if (sbus_esp.step == 0x04u && (sbus_esp.intr & ESP_INT_BSERV))
            sbus_esp.intr |= ESP_INT_FCMP;
        if (getenv("SPARC_ESP_TRACE")) {
            fprintf(stderr, "[ESP] SEL cmd=0x%02x dma=0 tgt=%u len=%u cdb=[%02x %02x %02x %02x %02x %02x] stat=0x%02x intr=0x%02x\n",
                    cmd, target, cdb_len,
                    cdb[0], cdb[1], cdb[2], cdb[3], cdb[4], cdb[5],
                    sbus_esp.stat, sbus_esp.intr);
        }
        break;
    }
    default:
        break;
    }
}

static t_uint64 sbus_dma_read(uint32 off)
{
    switch (off & 0x0Cu) {
    case 0x00: return (sbus_esp.dma_csr & 0x0FFFFFFFu) | 0xA0000000u; /* DMA2 ID */
    case 0x04: return sbus_esp.dma_addr;
    case 0x08: return sbus_esp.dma_bc;
    case 0x0C: return sbus_esp.dma_test;
    default:   return 0u;
    }
}

static void sbus_dma_write(uint32 off, uint32 val)
{
    if (getenv("SPARC_ESP_TRACE"))
        fprintf(stderr, "[ESP] DMA W off=0x%x val=0x%08x\n", off, val);
    switch (off & 0x0Cu) {
    case 0x00:
        if (val & 0x80u) { /* RESET */
            sbus_esp.dma_csr = 0u;
            sbus_esp.dma_addr = 0u;
            sbus_esp.dma_bc = 0u;
            sbus_esp.pending_dma_op = 0u;
        } else {
            sbus_esp.dma_csr = (val & ~ESP_DMA_INT_PEND) | (sbus_esp.dma_csr & ESP_DMA_INT_PEND);
            if (val & ESP_DMA_EN)
                sbus_esp_run_pending_dma();
        }
        sbus_esp_update_irq();
        break;
    case 0x04: sbus_esp.dma_addr = val; break;
    case 0x08: sbus_esp.dma_bc = val; break;
    case 0x0C: sbus_esp.dma_test = val; break;
    default: break;
    }
}

static uint8 sbus_esp_read(uint32 off)
{
    uint32 reg = (off >> 2) & 0x0Fu;
    switch (reg) {
    case 0: return (uint8)(sbus_esp.tcount & 0xFFu);
    case 1: return (uint8)((sbus_esp.tcount >> 8) & 0xFFu);
    case 2: return sbus_esp_fifo_pop();
    case 3: return sbus_esp.cmd;
    case 4: return sbus_esp.stat;
    case 5: {
        uint8 res = sbus_esp.intr;
        sbus_esp.intr = 0u;
        sbus_esp.stat &= (uint8)~ESP_STAT_INT;
        sbus_esp_update_irq();
        return res;
    }
    case 6: return sbus_esp.step;
    case 7: return (uint8)(sbus_esp.fifo_cnt & 0x1Fu);
    case 8: return sbus_esp.conf1;
    case 9: return sbus_esp.clkf;
    case 11: return sbus_esp.conf2;
    case 12: return sbus_esp.conf3;
    case 14: return (uint8)((sbus_esp.tcount >> 16) & 0xFFu);
    case 15: return sbus_esp.conf4;
    default: return 0u;
    }
}

static void sbus_esp_write(uint32 off, uint8 val)
{
    uint32 reg = (off >> 2) & 0x0Fu;
    switch (reg) {
    case 0: sbus_esp.tcount = (sbus_esp.tcount & ~0xFFu) | val; break;
    case 1: sbus_esp.tcount = (sbus_esp.tcount & ~0xFF00u) | ((uint32)val << 8); break;
    case 2: sbus_esp_fifo_push(val); break;
    case 3: sbus_esp_exec_cmd(val); break;
    case 4: sbus_esp.busid = val; break;
    case 5: sbus_esp.timeout = val; break;
    case 6: sbus_esp.synctp = val; break;
    case 7: sbus_esp.syncof = val; break;
    case 8: sbus_esp.conf1 = val; break;
    case 9: sbus_esp.clkf = val; break;
    case 11: sbus_esp.conf2 = val; break;
    case 12: sbus_esp.conf3 = val; break;
    case 14: sbus_esp.tcount = (sbus_esp.tcount & ~0xFF0000u) | ((uint32)val << 16); break;
    case 15: sbus_esp.conf4 = val; break;
    default: break;
    }
}

/* ==================== Minimal Am7990 LANCE (le@e,c00000 for Ultra 1) ==================== */
static struct {
    uint16 rap;
    uint16 csr[4];
    uint32 ledma_csr;
    uint32 ledma_tba;
} sbus_le;

static t_uint64 sbus_le_read(uint32 off)
{
    if ((off & 2u) == 0u) {
        uint16 v = (sbus_le.rap < 4u) ? sbus_le.csr[sbus_le.rap] : 0u;
        return v;
    }
    return sbus_le.rap;
}

static void sbus_le_write(uint32 off, uint16 val)
{
    if ((off & 2u) != 0u) {
        sbus_le.rap = val;
        return;
    }
    if (sbus_le.rap == 0u) {
        if (val & 0x0004u) /* STOP */
            sbus_le.csr[0] = 0x0004u;
        else if (val & 0x0001u) /* INIT */
            sbus_le.csr[0] = 0x0101u; /* INIT | IDON */
        else
            sbus_le.csr[0] = (uint16)(val & ~0x0100u);
    } else if (sbus_le.rap < 4u) {
        sbus_le.csr[sbus_le.rap] = val;
    }
}

static uint8 sbus_auxio_reg = 0u;

#endif /* SPARC_MACH_BUS == SPARC_BUS_SBUS */
