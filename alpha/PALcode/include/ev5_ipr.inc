; ev5_ipr.inc: DEC Alpha 21164/21164A (EV5/EV56) IPRs, PAL Vectors & PALTEMP Map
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
;   [EV5HRM] Alpha 21164 / 21164A Microprocessor Hardware Reference Manual
;            (DEC Order No. EC-QAEQB-TE / EC-Q9Z1B-TE):
;            - Ch. 2, Sec. 2.5 ("PALcode Instructions"): HW_MFPR/HW_LD/HW_MTPR/HW_REI/HW_ST
;            - Ch. 5, Sec. 5.1 ("IBox Internal Processor Registers", Table 5-1, pp. 5-2..5-18)
;            - Ch. 5, Sec. 5.2 ("MBox Internal Processor Registers", Table 5-2, pp. 5-19..5-34)
;            - Ch. 5, Sec. 5.3 ("PALcode Entry Points & Shadow Registers", Table 5-3, pp. 5-35..5-40)
;   [PALSDG] PALcode for Alpha Microprocessors System Design Guide
;            (DEC Order No. EC-QFGLC-TE, May 1996):
;            - Ch. 2 ("EV5 Implementation Notes") & Ch. 5 ("PALtemp Allocation")
; =============================================================================

; -----------------------------------------------------------------------------
; EV5/EV56 PALcode Hardware Trap/Interrupt Entry Offsets from PAL_BASE
; Source: [EV5HRM] Ch. 5, Sec. 5.3, Table 5-3 ("PALcode Entry Offsets")
; -----------------------------------------------------------------------------
.equ PALO_RESET,        0x0000          ; Hardware Reset / Power-up
.equ PALO_IACV,         0x0080          ; Instruction Access Control Violation / Bad VA
.equ PALO_INTR,         0x0100          ; Hardware / Software / AST Interrupt
.equ PALO_ITBM,         0x0180          ; Instruction Translation Buffer Miss
.equ PALO_DTBM,         0x0200          ; Data Translation Buffer Miss (Single)
.equ PALO_DTBM_D,       0x0280          ; Data Translation Buffer Double Miss (in PTE fetch)
.equ PALO_ALGN,         0x0300          ; Unaligned Data Access
.equ PALO_DFLT,         0x0380          ; Data Memory Management Fault (ACV/FOR/FOW/BVA)
.equ PALO_MCHK,         0x0400          ; Machine Check
.equ PALO_RSVI,         0x0480          ; Illegal / Reserved Instruction (OPCDEC)
.equ PALO_TRAP,         0x0500          ; Arithmetic / TRAPB Exception
.equ PALO_FDIS,         0x0580          ; Floating-Point Disabled
.equ PALO_CALLPR,       0x2000          ; Privileged CALL_PAL (fnc 0x00..0x3F -> 0x2000 + fnc*64)
.equ PALO_CALLUNPR,     0x3000          ; Unprivileged CALL_PAL (fnc 0x80..0xBF -> 0x3000 + (fnc&0x3F)*64)

; -----------------------------------------------------------------------------
; EV5/EV56 IBox Internal Processor Registers
; Source: [EV5HRM] Ch. 5, Sec. 5.1, Table 5-1 (IBox IPRs 0x100..0x157)
; -----------------------------------------------------------------------------
.equ EV5_ISR,           0x100           ; Interrupt Summary Register (RO)
.equ EV5_ITB_TAG,       0x101           ; ITB Tag Write (WO)
.equ EV5_ITB_PTE,       0x102           ; ITB PTE Read/Write (RW)
.equ EV5_ITB_ASN,       0x103           ; ITB Address Space Number <10:4> (RW)
.equ EV5_ITB_PTE_TEMP,  0x104           ; ITB PTE Temp Readout (RO)
.equ EV5_ITB_IA,        0x105           ; ITB Invalidate All (WO)
.equ EV5_ITB_IAP,       0x106           ; ITB Invalidate All Process (ASM==0) (WO)
.equ EV5_ITB_IS,        0x107           ; ITB Invalidate Single VA (WO)
.equ EV5_SIRR,          0x108           ; Software Interrupt Request <18:4> (RW)
.equ EV5_ASTRR,         0x109           ; AST Request Register <3:0> (RW)
.equ EV5_ASTEN,         0x10A           ; AST Enable Register <3:0> (RW)
.equ EV5_EXC_ADDR,      0x10B           ; Exception Address (bit 0 = saved PALmode) (RW)
.equ EV5_EXC_SUM,       0x10C           ; Exception Summary (R/WC)
.equ EV5_EXC_MASK,      0x10D           ; Exception Register Write Mask (RO)
.equ EV5_PAL_BASE,      0x10E           ; PALcode Base Physical Address <39:14> (RW)
.equ EV5_ICM,           0x10F           ; IBox Current Mode <4:3> (RW)
.equ EV5_IPL,           0x110           ; Interrupt Priority Level <4:0> (RW)
.equ EV5_INTID,         0x111           ; Interrupt ID <4:0> (RO)
.equ EV5_IFAULT_VA_FORM,0x112           ; IBox Formatted Fault VA (RO)
.equ EV5_IVPTBR,        0x113           ; IBox Virtual Page Table Base (RW)
.equ EV5_HWINT_CLR,     0x115           ; Hardware Interrupt Clear W1C (WO)
.equ EV5_SL_XMIT,       0x116           ; SROM Serial Line Transmit (WO)
.equ EV5_SL_RCV,        0x117           ; SROM Serial Line Receive (RO)
.equ EV5_ICSR,          0x118           ; IBox Control & Status Register (RW)
.equ EV5_IC_FLUSH_CTL,  0x119           ; ICache Flush Control (WO)
.equ EV5_ICPERR_STAT,   0x11A           ; ICache Parity Error Status (RW)
.equ EV5_PMCTR,         0x11C           ; Performance Monitor Counter (RW)

; -----------------------------------------------------------------------------
; EV5/EV56 MBox Internal Processor Registers
; Source: [EV5HRM] Ch. 5, Sec. 5.2, Table 5-2 (MBox IPRs 0x200..0x217)
; -----------------------------------------------------------------------------
.equ EV5_DTB_ASN,       0x200           ; DTB Address Space Number <63:57> (WO)
.equ EV5_DTB_CM,        0x201           ; DTB Current Mode <4:3> (RW)
.equ EV5_DTB_TAG,       0x202           ; DTB Tag Write (WO)
.equ EV5_DTB_PTE,       0x203           ; DTB PTE Read/Write (RW)
.equ EV5_DTB_PTE_TEMP,  0x204           ; DTB PTE Temp Readout (RO)
.equ EV5_MM_STAT,       0x205           ; Memory Management Status (RO)
.equ EV5_VA,            0x206           ; Faulting Virtual Address (RO)
.equ EV5_VA_FORM,       0x207           ; MBox Formatted Fault VA (RO)
.equ EV5_MVPTBR,        0x208           ; MBox Virtual Page Table Base (RW)
.equ EV5_DTB_IAP,       0x209           ; DTB Invalidate All Process (WO)
.equ EV5_DTB_IA,        0x20A           ; DTB Invalidate All (WO)
.equ EV5_DTB_IS,        0x20B           ; DTB Invalidate Single VA (WO)
.equ EV5_ALT_MODE,      0x20C           ; Alternate Access Mode <4:3> (RW)
.equ EV5_CC,            0x20D           ; Cycle Counter <63:32> offset write (RW)
.equ EV5_CC_CTL,        0x20E           ; Cycle Counter Control (bit 32 = enable) (WO)
.equ EV5_MCSR,          0x20F           ; MBox Control & Status Register (RW)
.equ EV5_DC_FLUSH,      0x210           ; DCache Flush (WO)
.equ EV5_DC_PERR_STAT,  0x212           ; DCache Parity Error Status (RW)
.equ EV5_DC_MODE,       0x216           ; DCache Mode (RW)
.equ EV5_MAF_MODE,      0x217           ; Miss Address File Mode (RW)

; -----------------------------------------------------------------------------
; ICSR, MCSR, MM_STAT, CC_CTL Bitfields
; Source: [EV5HRM] Sec. 5.1.24 (ICSR), Sec. 5.2.15 (MCSR), Sec. 5.2.6 (MM_STAT)
; -----------------------------------------------------------------------------
.equ ICSR_BSE_V,        17              ; Byte/Word Short Enable (EV56)
.equ ICSR_FPE_V,        26              ; Floating Point Enable bit
.equ ICSR_HWE_V,        27              ; PAL Instruction Enable in Kernel Mode
.equ ICSR_SPE0_V,       28              ; IBox 32-bit Superpage Enable bit <0>
.equ ICSR_SPE1_V,       29              ; IBox 43-bit KSEG Superpage Enable bit <1>
.equ ICSR_SDE_V,        30              ; Shadow Register Enable (R8-R14, R25 in PAL)
.equ ICSR_CRDE_V,       32              ; Correctable Read Data Interrupt Enable
.equ ICSR_SLE_V,        33              ; Serial Line Interrupt Enable
.equ ICSR_NT_V,         28              ; ICSR<29:28> = 01 enables 32-bit NT superpage

.equ ICSR_INIT_VAL,     ((1 << 17) | (1 << 26) | (1 << 27) | (1 << 29) | (1 << 30))
.equ MCSR_INIT_VAL,     (1 << 2)        ; MCSR<2:1> = 10 -> 43-bit KSEG Superpage Enable

.equ MCSR_BIGEND_V,     0
.equ MCSR_SPE0_V,       1               ; MBox 32-bit superpage enable
.equ MCSR_SPE1_V,       2               ; MBox 43-bit KSEG superpage enable
.equ MCSR_NT_V,         3
.equ MCSR_DBG_V,        4

.equ MM_STAT_WR_V,      0               ; 1 = Write / STx, 0 = Read / LDx
.equ MM_STAT_ACV_V,     1               ; Access Control Violation
.equ MM_STAT_FOR_V,     2               ; Fault On Read
.equ MM_STAT_FOW_V,     3               ; Fault On Write
.equ MM_STAT_TBM_V,     4               ; DTB Miss
.equ MM_STAT_BVA_V,     5               ; Bad VA Format

.equ CC_CTL_ENB_BIT,    32              ; Bit 32 enables PCC counter

; Hardware Processor Modes (ICM / DTB_CM / ALT_MODE <4:3>)
.equ HW_MODE_K,         (0 << 3)        ; Kernel mode (0x00)
.equ HW_MODE_E,         (1 << 3)        ; Executive / UNIX User mode (0x08)
.equ HW_MODE_S,         (2 << 3)        ; Supervisor mode (0x10)
.equ HW_MODE_U,         (3 << 3)        ; User mode (0x18)

; -----------------------------------------------------------------------------
; Shared PALTEMP[0..23] Register File Assignment (IPRs 0x140..0x157)
; Source: [PALSDG] Ch. 5 ("PALtemp Assignment"); [EV5HRM] Sec. 5.3
;
; Note: PALTEMP[20] holds PTBR (VMS/Console), PALTEMP[12] holds PTBR PFN (OSF/1),
; matching standard Alpha SRM & SIMH EV5 console PTE lookup convention.
; -----------------------------------------------------------------------------
.equ PT_PS,             0x140           ; PALTEMP0: Software PS / Console flags
.equ PT_ENT_UNA,        0x141           ; PALTEMP1: OSF/1 entUna vector
.equ PT_ENT_IF,         0x142           ; PALTEMP2: OSF/1 entIF vector
.equ PT_ENT_SYS,        0x143           ; PALTEMP3: OSF/1 entSys vector
.equ PT_ENT_MM,         0x144           ; PALTEMP4: OSF/1 entMM vector
.equ PT_ENT_INT,        0x145           ; PALTEMP5: OSF/1 entInt vector
.equ PT_ENT_ARITH,      0x146           ; PALTEMP6: OSF/1 entArith vector
.equ PT_KGP,            0x147           ; PALTEMP7: OSF/1 Kernel Global Pointer (kgp)
.equ PT_KSP,            0x148           ; PALTEMP8: Kernel Stack Pointer (ksp)
.equ PT_USP,            0x149           ; PALTEMP9: User Stack Pointer (usp)
.equ PT_PCBB,           0x14A           ; PALTEMP10: Physical HWPCB Base (pcbb / scbb aux)
.equ PT_VIRBND,         0x14B           ; PALTEMP11: Virtual Address Boundary
.equ PT_PTBR,           0x14C           ; PALTEMP12: OSF/1 Page Table Base PFN
.equ PT_SYSPTBR,        0x14D           ; PALTEMP13: System Page Table Base
.equ PT_SYSVAL,         0x14E           ; PALTEMP14: OSF/1 sysval / VMS PRBR
.equ PT_UNIQUE,         0x14F           ; PALTEMP15: Thread-unique value (rdunique / RD_UNQ)
.equ PT_MCES,           0x150           ; PALTEMP16: Machine Check Error Summary (MCES)
.equ PT_SCBB,           0x151           ; PALTEMP17: OpenVMS SCB Physical Base
.equ PT_ESP,            0x152           ; PALTEMP18: OpenVMS Executive SP
.equ PT_SSP,            0x153           ; PALTEMP19: OpenVMS Supervisor SP
.equ PT_VMS_PTBR,       0x154           ; PALTEMP20: Console/VMS PTBR byte address (PFN<<13)
.equ PT_MEMSIZE,        0x155           ; PALTEMP21: Good physical memory size in bytes
.equ PT_WHAMI,          0x156           ; PALTEMP22: CPU ID (0 on UP Miata 433au)
.equ PT_SCRATCH,        0x157           ; PALTEMP23: PAL scratch / DATFX / SRM state
