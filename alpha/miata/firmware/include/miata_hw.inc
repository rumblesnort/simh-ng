; miata_hw.inc: Digital Personal WorkStation 433au (Miata) & 21174 Pyxis Map
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Redistribution and use in source and binary forms, with or without
; modification, are permitted provided that the following conditions are met:
;
; 1. Redistributions of source code must retain the above copyright notice,
;    this list of conditions and the following disclaimer.
; 2. Redistributions in binary form must reproduce the above copyright notice,
;    this list of conditions and the following disclaimer in the documentation
;    and/or other materials provided with the distribution.
; 3. Neither the name of the copyright holder nor the names of its
;    contributors may be used to endorse or promote products derived from
;    this software without specific prior written permission.
;
; THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
; AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
; IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
; ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
; LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
; CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
; SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
; INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
; CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
; ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
; POSSIBILITY OF SUCH DAMAGE.
;
; =============================================================================
; Clean-Room Sources Cited:
;   [PYXIS] 21174 Core Logic Chip Technical Reference Manual & DIGITAL Personal
;           WorkStation a-Series / au-Series (Miata) Technical Summary (EK-ALMIA-UI):
;           - Ch. 2: 40-Bit Physical Address Space Map (Sparse/Dense/BWX PCI, CSRs)
;           - Ch. 3: Pyxis CSRs (0x87_4000_0000), DMA Windows (0x87_6000_0000),
;             Interrupt Control (0x87_A000_0000)
;           - Ch. 4: Miata PCI Topology (82378ZB SIO, 21152 P2P, 21143 NIC, ISP1020)
;   [PALSDG] PALcode for Alpha Microprocessors System Design Guide (EC-QFGLC-TE):
;           - Ch. 2 / Sec. 2.2: SROM Power-Up Parameter Block (R16..R21 = a0..a5)
; =============================================================================

; -----------------------------------------------------------------------------
; 21174 Pyxis 40-bit Physical I/O Addresses ([PYXIS] Ch. 2 & Ch. 3)
; -----------------------------------------------------------------------------
.equ PYXIS_CSR_BASE,        0x0000008740000000
.equ PYXIS_MCR_BASE,        0x0000008750000000
.equ PYXIS_WIN_BASE,        0x0000008760000000
.equ PYXIS_INT_BASE,        0x00000087A0000000
.equ PYXIS_BWX_MEM_BASE,    0x0000008800000000
.equ PYXIS_BWX_IO_BASE,     0x0000008900000000
.equ PYXIS_BWX_CFG0_BASE,   0x0000008A00000000
.equ PYXIS_BWX_CFG1_BASE,   0x0000008B00000000
.equ PYXIS_SPARSE_IO_B_BASE, 0x00000085C0000000 ; Sparse PCI/ISA I/O Region B (no HAE_IO)
.equ PYXIS_RTC_SPARSE_BASE,  0x00000085C0000E00 ; Sparse I/O B + (0x70 << 5): +0x00=0x70, +0x20=0x71

; Pyxis CSR Offsets (from PYXIS_CSR_BASE):
.equ PYXIS_CSR_REV,         0x0080
.equ PYXIS_CSR_CTRL,        0x0100
.equ PYXIS_CSR_CNFG,        0x0140          ; Bit 0 = BWEN (BWX Enable)
.equ PYXIS_CSR_HAE_MEM,     0x0400
.equ PYXIS_CSR_HAE_IO,      0x0440
.equ PYXIS_CSR_ERR,         0x8200
.equ PYXIS_CSR_ERR_MASK,    0x8280

; Pyxis Interrupt Controller Offsets (from PYXIS_INT_BASE):
.equ PYXIS_INT_REQ,         0x0000
.equ PYXIS_INT_MASK,        0x0040
.equ PYXIS_INT_HILO,        0x00C0      ; INTENTIONAL QUIRK: OSes preserve SRM handoff polarity (MX5/MiataGL)
.equ PYXIS_INT_ROUTE,       0x0140
.equ PYXIS_INT_CNFG,        0x01C0
.equ PYXIS_RT_COUNT,        0x0200      ; INTENTIONAL QUIRK: OSes preserve SRM handoff RT_COUNT state

; Pyxis DMA Window 0 Offsets (from PYXIS_WIN_BASE):
.equ PYXIS_W0_BASE,         0x0400
.equ PYXIS_W0_MASK,         0x0440
.equ PYXIS_T0_BASE,         0x0480

; -----------------------------------------------------------------------------
; Legacy SuperI/O ISA Peripheral Ports (via PYXIS_BWX_IO_BASE + port)
; Source: Intel 82378ZB SIO Datasheet & PC/AT 16550A / 8259A / 8254 / MC146818
; -----------------------------------------------------------------------------
.equ COM1_BASE_PORT,        0x3F8
.equ COM2_BASE_PORT,        0x2F8
.equ UART_RBR,              0               ; Receive Buffer (DLAB=0)
.equ UART_THR,              0               ; Transmit Holding (DLAB=0)
.equ UART_DLL,              0               ; Divisor Latch Low (DLAB=1)
.equ UART_IER,              1               ; Interrupt Enable
.equ UART_DLM,              1               ; Divisor Latch High (DLAB=1)
.equ UART_FCR,              2               ; FIFO Control
.equ UART_LCR,              3               ; Line Control (0x03 = 8N1, 0x80 = DLAB)
.equ UART_MCR,              4               ; Modem Control
.equ UART_LSR,              5               ; Line Status (bit 0 = DR, bit 5 = THRE, bit 6 = TEMT)

.equ PIC1_CMD_PORT,         0x020
.equ PIC1_DATA_PORT,        0x021
.equ PIC2_CMD_PORT,         0x0A0
.equ PIC2_DATA_PORT,        0x0A1
.equ PIC_EOI,               0x20

.equ PIT_CH0_PORT,          0x040
.equ PIT_CTRL_PORT,         0x043

.equ RTC_ADDR_PORT,         0x070
.equ RTC_DATA_PORT,         0x071
.equ RTC_REG_A,             0x0A
.equ RTC_REG_B,             0x0B
.equ RTC_REG_C,             0x0C

; -----------------------------------------------------------------------------
; QLogic ISP1020 PCI SCSI Controller (PCI Bus 1, Slot 8, Function 0)
; Default BAR0 I/O Space configured on Miata PCI1 (0x9000 or read via CFG1)
; Source: QLogic ISP1020 Programmer's Reference & Miata Technical Summary
; -----------------------------------------------------------------------------
.equ ISP_PCI_BUS,           1
.equ ISP_PCI_SLOT,          8
.equ ISP_PCI_FUNC,          0
.equ ISP_REG_ICR,           0x08            ; Interface Control Register (bit 0 = soft reset)
.equ ISP_REG_ISR,           0x0A            ; Interface Status Register
.equ ISP_REG_SEMA,          0x0C            ; Semaphore Register
.equ ISP_REG_MBOX0,         0x70            ; Mailbox 0..7 at 0x70..0x7E (2B each)
.equ ISP_REG_MBOX1,         0x72
.equ ISP_REG_MBOX2,         0x74
.equ ISP_REG_MBOX3,         0x76
.equ ISP_REG_MBOX4,         0x78
.equ ISP_REG_MBOX5,         0x7A
.equ ISP_REG_HCCR,          0xC0            ; Host Command & Control Register
.equ ISP_MBOX_CMD_EXEC_IOCB,0x0012          ; Execute IOCB at PA [MBOX2<<16 | MBOX3]

; -----------------------------------------------------------------------------
; SROM -> SRM/PALcode Power-Up Handoff Registers ([PALSDG] Ch. 2.2)
;   R16 (a0) = Processor ID (EV56)
;   R17 (a1) = Good physical memory size in bytes
;   R18 (a2) = Cycle time in picoseconds
;   R19 (a3) = SROM signature (0xDECB0001)
;   R20 (a4) = Active CPU bitmask
;   R21 (a5) = System context
; -----------------------------------------------------------------------------
.equ SROM_SIG_VALID,        0xDECB0001
