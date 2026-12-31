; alpha_pal_nt.inc: Clean-Room EV5/EV56 Windows NT PALcode Definitions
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
;   [EV5HRM]  Alpha 21164 / 21164A Microprocessor Hardware Reference Manual
;             (DEC Order No. EC-QAEQB-TE)
;   [AARM3]   Alpha Architecture Reference Manual, 3rd Ed. (EY-T132E-DP)
;   [NTALPHA] Windows NT Alpha AXP Calling Standard & public Windows NT 4.0
;             DDK architecture definitions (ntalpha.h)
; =============================================================================

; -----------------------------------------------------------------------------
; Windows NT Privileged CALL_PAL Opcodes (0x00..0x3F)
; Prefixed with NT_ to avoid collisions with OSF/1 and VMS CALL_PAL names.
; -----------------------------------------------------------------------------
.equ NT_HALT,           0x00
.equ NT_RESTART,        0x01
.equ NT_DRAINA,         0x02
.equ NT_REBOOT,         0x03
.equ NT_INITPAL,        0x04
.equ NT_WRENTRY,        0x05
.equ NT_SWPIRQL,        0x06
.equ NT_RDPIRQL,        0x07
.equ NT_DI,             0x08
.equ NT_EI,             0x09
.equ NT_SWPPAL,         0x0A
.equ NT_SSIR,           0x0C
.equ NT_CSIR,           0x0D
.equ NT_RFE,            0x0E
.equ NT_RETSYS,         0x0F
.equ NT_SWPCTX,         0x10
.equ NT_SWPPROCESS,     0x11
.equ NT_RDMCES,         0x12
.equ NT_WRMCES,         0x13
.equ NT_TBIA,           0x14
.equ NT_TBIS,           0x15
.equ NT_DTBIS,          0x16
.equ NT_TBISASN,        0x17
.equ NT_RDCNTRS,        0x18
.equ NT_RDSTATE,        0x19
.equ NT_INITPCR,        0x1A
.equ NT_WRPERFMON,      0x1B
.equ NT_RDPCR,          0x1E
.equ NT_RDTHREAD,       0x1F

; -----------------------------------------------------------------------------
; Windows NT Unprivileged CALL_PAL Opcodes (0x80..0xBF)
; -----------------------------------------------------------------------------
.equ NT_BPT,            0x80
.equ NT_BUGCHK,         0x81
.equ NT_CALLSYS,        0x83
.equ NT_IMB,            0x86
.equ NT_RDUNIQUE,       0x9E
.equ NT_WRUNIQUE,       0x9F
.equ NT_GENTRAP,        0xAA
.equ NT_RDTEB,          0xAB
.equ NT_KBPT,           0xAC
.equ NT_CALLKD,         0xAD

; -----------------------------------------------------------------------------
; EV5 PALTEMP Register Allocation (0x140..0x157)
; -----------------------------------------------------------------------------
.equ PT_NT_PCR,         0x140           ; KPCR virtual/KSEG0 address
.equ PT_NT_THREAD,      0x141           ; Current KTHREAD pointer
.equ PT_NT_TEB,         0x142           ; Current TEB pointer
.equ PT_NT_PTBR,        0x143           ; L1 Page Directory PFN (23-bit)
.equ PT_NT_KSP,         0x144           ; Saved Kernel Stack Pointer
.equ PT_NT_USP,         0x145           ; Saved User Stack Pointer
.equ PT_NT_ENT_INT,     0x146           ; Interrupt handler entry
.equ PT_NT_ENT_ARITH,   0x147           ; Arithmetic trap handler entry
.equ PT_NT_ENT_MM,      0x148           ; Memory management fault entry
.equ PT_NT_ENT_SYS,     0x149           ; System call (CALLSYS) entry
.equ PT_NT_ENT_GEN,     0x14A           ; General/Bugcheck/GENTRAP entry
.equ PT_NT_MCES,        0x14B           ; Machine Check Error Summary
.equ PT_NT_IRQL,        0x14C           ; Current NT IRQL (0..31)
.equ PT_NT_ASN,         0x14D           ; Current Address Space Number
.equ PT_NT_PSR,         0x14E           ; Saved PSR / mode bits
.equ PT_NT_VPTBR,       0x14F           ; Virtual Page Table Base (0xFFFFFFFFC0000000)
.equ PT_NT_SCR0,        0x150           ; Scratch 0
.equ PT_NT_SCR1,        0x151           ; Scratch 1
.equ PT_NT_SCR2,        0x152           ; Scratch 2
.equ PT_NT_SCR3,        0x153           ; Scratch 3
.equ PT_NT_SCR4,        0x154           ; Scratch 4
.equ PT_NT_SCR5,        0x155           ; Scratch 5
.equ PT_NT_SCR6,        0x156           ; Scratch 6
.equ PT_NT_SCR7,        0x157           ; Scratch 7

; -----------------------------------------------------------------------------
; Windows NT 32-Level IRQL Constants
; -----------------------------------------------------------------------------
.equ PASSIVE_LEVEL,     0
.equ APC_LEVEL,         1
.equ DPC_LEVEL,         2
.equ CLOCK2_LEVEL,      28
.equ IPI_LEVEL,         29
.equ POWER_LEVEL,       30
.equ HIGH_LEVEL,        31

; -----------------------------------------------------------------------------
; 4-Byte Windows NT HARDWARE_PTE Bitfields (8 KB pages)
; -----------------------------------------------------------------------------
.equ NTPTE_V,           0x0001          ; Valid
.equ NTPTE_OWNER,       0x0002          ; 0 = Kernel, 1 = User
.equ NTPTE_DIRTY,       0x0004          ; 1 = Writable (FOW=0), 0 = Clean (FOW=1)
.equ NTPTE_GLOBAL,      0x0010          ; Global (ASM=1)
.equ NTPTE_GH_MASK,     0x0060          ; Granularity Hint <6:5>
.equ NTPTE_PFN_SHIFT,   9               ; PFN in bits <31:9>

; -----------------------------------------------------------------------------
; Minimal NT Trap Frame Layout (all offsets < 0x200 for 10-bit HW_LD/HW_ST)
; -----------------------------------------------------------------------------
.equ NTF_FIR,           0x000           ; Faulting Instruction Address (PC)
.equ NTF_PSR,           0x008           ; Saved PSR (bit 0 = mode, bits 7:3 = IRQL)
.equ NTF_SP,            0x010           ; Saved SP (USP or KSP)
.equ NTF_GP,            0x018           ; Saved GP ($29)
.equ NTF_RA,            0x020           ; Saved RA ($26)
.equ NTF_A0,            0x028           ; Saved $16
.equ NTF_A1,            0x030           ; Saved $17
.equ NTF_A2,            0x038           ; Saved $18
.equ NTF_A3,            0x040           ; Saved $19
.equ NTF_A4,            0x048           ; Saved $20
.equ NTF_A5,            0x050           ; Saved $21
.equ NTF_T0,            0x058           ; Saved $1
.equ NTF_T1,            0x060           ; Saved $2
.equ NTF_V0,            0x068           ; Saved $0
.equ NTF_SIZE,          0x080           ; 128-byte aligned trap frame

; -----------------------------------------------------------------------------
; NT SWPCTX Context Block Layout (64-bit aligned, < 0x200)
; -----------------------------------------------------------------------------
.equ NTCTX_KSP,         0x000           ; Kernel Stack Pointer
.equ NTCTX_USP,         0x008           ; User Stack Pointer
.equ NTCTX_PTBR,        0x010           ; L1 Page Directory PFN
.equ NTCTX_ASN,         0x018           ; Address Space Number
.equ NTCTX_TEB,         0x020           ; Thread Environment Block
.equ NTCTX_THREAD,      0x028           ; KTHREAD pointer
