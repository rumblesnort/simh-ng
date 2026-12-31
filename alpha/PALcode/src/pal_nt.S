; pal_nt.S: Clean-Room EV5/EV56 Windows NT PALcode (16 KB)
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
;             (DEC Order No. EC-QAEQB-TE, Ch. 2.5 & Ch. 5)
;   [AARM3]   Alpha Architecture Reference Manual, 3rd Ed. (EY-T132E-DP)
;   [NTALPHA] Windows NT Alpha AXP Calling Standard & Windows NT 4.0 DDK
;             architecture definitions (ntalpha.h)
; =============================================================================

pal_nt_base:

; -----------------------------------------------------------------------------
; 0x0000: PALO_RESET — Hardware Reset / Power-Up Entry
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_RESET
nt_pal_reset:
        CALL_PAL 0x00                   ; Halt if entered unexpectedly via reset

; -----------------------------------------------------------------------------
; 0x0080: PALO_IACV — Instruction Access Control Violation / Bad VA
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_IACV
nt_pal_iacv:
        LDA     $8, 1($31)              ; a0 = fault code 1 (IACV)
        HW_MFPR $9, EV5_EXC_ADDR        ; a1 = faulting PC
        BR      $31, nt_mm_fault_common

; -----------------------------------------------------------------------------
; 0x0100: PALO_INTR — Hardware / Software / AST Interrupt
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_INTR
nt_pal_intr:
        BR      $31, nt_intr_common

; -----------------------------------------------------------------------------
; 0x0180: PALO_ITBM — Instruction Translation Buffer Miss (2-level 4-byte NT PTE)
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_ITBM
nt_pal_itbm:
        HW_MFPR $8, EV5_EXC_ADDR        ; $8 = faulting VA
        HW_MFPR $9, PT_NT_PTBR          ; $9 = L1 Page Directory PFN
        SLL     $9, 13, $9              ; $9 = L1 phys base
        SRL     $8, 24, $10             ; L1 index = VA<31:24>
        AND     $10, 0xFF, $10
        S4ADDQ  $10, $9, $9             ; $9 = &L1_PDE
        HW_LD/PHYS/LONG $10, 0($9)      ; load 4-byte PDE
        ZAPNOT  $10, 0x0F, $10
        BLBC    $10, nt_itbm_tnv        ; bit 0 (Valid) == 0 -> TNV
        SRL     $10, 9, $10             ; L2 PFN = PDE<31:9>
        SLL     $10, 13, $10            ; L2 phys base
        SRL     $8, 13, $11             ; L2 index = VA<23:13>
        LDA     $12, 0x7FF($31)
        AND     $11, $12, $11
        S4ADDQ  $11, $10, $10           ; $10 = &L2_PTE
        HW_LD/PHYS/LONG $11, 0($10)     ; load 4-byte PTE
        ZAPNOT  $11, 0x0F, $11
        BLBC    $11, nt_itbm_tnv        ; bit 0 (Valid) == 0 -> TNV
        BR      $31, nt_itbm_load_pte
nt_itbm_tnv:
        LDA     $8, 2($31)              ; fault code 2 (ITB TNV)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_mm_fault_common

; -----------------------------------------------------------------------------
; 0x0200: PALO_DTBM — Data Translation Buffer Miss (2-level 4-byte NT PTE)
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_DTBM
nt_pal_dtbm:
        HW_MFPR $8, EV5_VA              ; $8 = faulting VA
        HW_MFPR $9, PT_NT_PTBR          ; $9 = L1 Page Directory PFN
        SLL     $9, 13, $9
        SRL     $8, 24, $10
        AND     $10, 0xFF, $10
        S4ADDQ  $10, $9, $9
        HW_LD/PHYS/LONG $10, 0($9)
        ZAPNOT  $10, 0x0F, $10
        BLBC    $10, nt_dtbm_tnv
        SRL     $10, 9, $10
        SLL     $10, 13, $10
        SRL     $8, 13, $11
        LDA     $12, 0x7FF($31)
        AND     $11, $12, $11
        S4ADDQ  $11, $10, $10
        HW_LD/PHYS/LONG $11, 0($10)
        ZAPNOT  $11, 0x0F, $11
        BLBC    $11, nt_dtbm_tnv
        BR      $31, nt_dtbm_load_pte
nt_dtbm_tnv:
        LDA     $8, 3($31)              ; fault code 3 (DTB TNV)
        HW_MFPR $9, EV5_VA
        BR      $31, nt_mm_fault_common

; -----------------------------------------------------------------------------
; 0x0280: PALO_DTBM_D — Double Data TB Miss (in PTE fetch)
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_DTBM_D
nt_pal_dtbm_d:
        LDA     $8, 4($31)              ; fault code 4 (Double DTB Miss)
        HW_MFPR $9, EV5_VA
        BR      $31, nt_mm_fault_common

; -----------------------------------------------------------------------------
; 0x0300: PALO_ALGN — Unaligned Data Access
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_ALGN
nt_pal_algn:
        LDA     $8, 5($31)              ; fault code 5 (ALGN)
        HW_MFPR $9, EV5_VA
        BR      $31, nt_gen_fault_common

; -----------------------------------------------------------------------------
; 0x0380: PALO_DFLT — Data Memory Management Fault (ACV/FOR/FOW/BVA)
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_DFLT
nt_pal_dflt:
        HW_MFPR $8, EV5_MM_STAT         ; $8 = MM_STAT (WR/ACV/FOR/FOW/BVA)
        HW_MFPR $9, EV5_VA              ; $9 = faulting VA
        BR      $31, nt_mm_fault_common

; -----------------------------------------------------------------------------
; 0x0400: PALO_MCHK — Machine Check
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_MCHK
nt_pal_mchk:
        LDA     $8, 6($31)              ; fault code 6 (MCHK)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

; -----------------------------------------------------------------------------
; 0x0480: PALO_RSVI — Illegal / Reserved Instruction
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_RSVI
nt_pal_rsvi:
        LDA     $8, 7($31)              ; fault code 7 (RSVI)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

; -----------------------------------------------------------------------------
; 0x0500: PALO_TRAP — Arithmetic / TRAPB Exception
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_TRAP
nt_pal_trap:
        HW_MFPR $8, EV5_EXC_SUM
        HW_MTPR $31, EV5_EXC_SUM        ; W1C clear EXC_SUM
        HW_MFPR $9, EV5_EXC_ADDR
        HW_MFPR $14, PT_NT_ENT_ARITH
        BR      $31, nt_dispatch_trap

; -----------------------------------------------------------------------------
; 0x0580: PALO_FDIS — Floating-Point Disabled
; -----------------------------------------------------------------------------
        .org    pal_nt_base + PALO_FDIS
nt_pal_fdis:
        LDA     $8, 8($31)              ; fault code 8 (FDIS)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

; =============================================================================
; Shared Trap / Fault / Interrupt Dispatch Helpers (0x0600..0x1FFF)
; =============================================================================
        .org    pal_nt_base + 0x0600

nt_itbm_load_pte:
        SRL     $11, 9, $12             ; PFN = PTE<31:9>
        SLL     $12, 32, $12            ; PFN -> <54:32>
        AND     $11, 0x70, $13          ; ASM (bit 4) + GH (bits 6:5)
        BIS     $12, $13, $12
        LDA     $13, 0x0101($31)        ; PTE_V | PTE_KRE
        BIS     $12, $13, $12
        AND     $11, NTPTE_OWNER, $13   ; Owner == 1 -> PTE_URE (bit 11 = 0x0800)
        BEQ     $13, 1f
        LDA     $13, 0x0800($31)
        BIS     $12, $13, $12
1:      HW_MTPR $8, EV5_ITB_TAG
        HW_MTPR $12, EV5_ITB_PTE
        HW_REI

nt_dtbm_load_pte:
        SRL     $11, 9, $12
        SLL     $12, 32, $12
        AND     $11, 0x70, $13          ; ASM + GH
        BIS     $12, $13, $12
        LDA     $13, 0x1101($31)        ; PTE_V | PTE_KRE | PTE_KWE
        BIS     $12, $13, $12
        AND     $11, NTPTE_OWNER, $13   ; Owner == 1 -> PTE_URE | PTE_UWE (0x8800)
        BEQ     $13, 1f
        LI      $13, 0x8800
        BIS     $12, $13, $12
1:      AND     $11, NTPTE_DIRTY, $13   ; Dirty == 0 -> PTE_FOW
        BNE     $13, 2f
        BIS     $12, 0x04, $12
2:      HW_MTPR $12, EV5_DTB_PTE
        HW_MTPR $8, EV5_DTB_TAG
        HW_REI

nt_mm_fault_common:
        HW_MFPR $14, PT_NT_ENT_MM
        BR      $31, nt_dispatch_trap

nt_gen_fault_common:
        HW_MFPR $14, PT_NT_ENT_GEN
        BR      $31, nt_dispatch_trap

; nt_intr_common: Decode EV5 INTID/ISR/SIRR -> NT IRQL, dispatch PT_NT_ENT_INT
nt_intr_common:
        HW_MFPR $8, EV5_INTID           ; $8 = interrupt level (1..31)
        AND     $8, 0x1F, $8
        HW_MFPR $9, EV5_ISR             ; $9 = ISR
        ; Clear software interrupt if level <= 15 (SIRR)
        CMPULE  $8, 15, $10
        BEQ     $10, 1f
        HW_MFPR $11, EV5_SIRR
        LDA     $12, 1($31)
        SUBQ    $8, 1, $13
        SLL     $12, $13, $12
        SLL     $12, 4, $12             ; EV5 SIRR<18:4>
        BIC     $11, $12, $11
        HW_MTPR $11, EV5_SIRR
1:      HW_MTPR $8, EV5_IPL             ; raise IPLR to new IRQL
        HW_MTPR $8, PT_NT_IRQL
        HW_MFPR $14, PT_NT_ENT_INT
        BR      $31, nt_dispatch_trap

; nt_dispatch_trap:
;   In:  $8 = arg0 (fault code / MM_STAT / INTID)
;        $9 = arg1 (fault VA / PC / ISR)
;        $14 = target kernel handler VA (KSEG0)
;   Saves minimal KTRAP_FRAME on Kernel SP, switches to Kernel mode, HW_REI.
nt_dispatch_trap:
        BEQ     $14, nt_halt_loop       ; no handler registered -> halt
        HW_MFPR $10, EV5_ICM            ; $10 = previous mode (0=K, 0x18=U)
        BNE     $10, 1f
        BIS     $30, $31, $11           ; already kernel: use current SP
        BR      $31, 2f
1:      HW_MTPR $30, PT_NT_USP          ; user mode: save USP
        HW_MFPR $11, PT_NT_KSP          ; load KSP
2:      HW_MTPR $31, EV5_ICM            ; Switch to Kernel mode BEFORE kernel-stack stores
        HW_MTPR $31, EV5_DTB_CM
        LDA     $11, -NTF_SIZE($11)     ; allocate KTRAP_FRAME
        HW_MFPR $12, EV5_EXC_ADDR
        HW_ST/VIRT/QUAD $12, NTF_FIR($11)
        HW_MFPR $13, PT_NT_IRQL
        SLL     $13, 3, $13
        SRL     $10, 3, $10             ; mode<4:3> -> bit 0..1
        BIS     $13, $10, $13           ; PSR = (IRQL << 3) | prev_mode
        HW_ST/VIRT/QUAD $13, NTF_PSR($11)
        HW_ST/VIRT/QUAD $30, NTF_SP($11)
        HW_ST/VIRT/QUAD $29, NTF_GP($11)
        HW_ST/VIRT/QUAD $26, NTF_RA($11)
        HW_ST/VIRT/QUAD $16, NTF_A0($11)
        HW_ST/VIRT/QUAD $17, NTF_A1($11)
        HW_ST/VIRT/QUAD $18, NTF_A2($11)
        BIS     $11, $31, $30           ; SP = KTRAP_FRAME
        BIS     $8, $31, $16            ; a0 = arg0
        BIS     $9, $31, $17            ; a1 = arg1
        BIS     $11, $31, $18           ; a2 = trap_frame
        BIC     $14, 3, $14
        HW_MTPR $14, EV5_EXC_ADDR
        HW_REI

nt_halt_loop:
        CALL_PAL 0x00
        BR      $31, nt_halt_loop

; =============================================================================
; 0x2000: PALO_CALLPR — Privileged CALL_PAL (0x00..0x3F, 64 bytes per slot)
; =============================================================================
        .org    pal_nt_base + PALO_CALLPR + (NT_HALT << 6)
        CALL_PAL 0x00

        .org    pal_nt_base + PALO_CALLPR + (NT_RESTART << 6)
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_DRAINA << 6)
        MB
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_REBOOT << 6)
        CALL_PAL 0x00

        .org    pal_nt_base + PALO_CALLPR + (NT_INITPAL << 6)
        ; a0 = PTBR (L1 PFN), a1 = KSP, a2 = KPCR
        HW_MTPR $16, PT_NT_PTBR
        HW_MTPR $17, PT_NT_KSP
        HW_MTPR $18, PT_NT_PCR
        BIS     $31, $31, $0
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_WRENTRY << 6)
        BR      $31, nt_wrentry_common

        .org    pal_nt_base + PALO_CALLPR + (NT_SWPIRQL << 6)
        ; a0 = new IRQL (0..31); returns old IRQL in v0 ($0)
        HW_MFPR $0, PT_NT_IRQL
        AND     $16, 0x1F, $8
        HW_MTPR $8, PT_NT_IRQL
        HW_MTPR $8, EV5_IPL
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_RDPIRQL << 6)
        HW_MFPR $0, PT_NT_IRQL
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_DI << 6)
        HW_MFPR $0, PT_NT_IRQL
        LDA     $8, HIGH_LEVEL($31)
        HW_MTPR $8, PT_NT_IRQL
        HW_MTPR $8, EV5_IPL
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_EI << 6)
        HW_MTPR $31, PT_NT_IRQL
        HW_MTPR $31, EV5_IPL
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_SWPPAL << 6)
        ; Architected SWPPAL (0x0A): transfer control IN PAL MODE to PA a0 ($16),
        ; preserving a0..a5 ($16..$21), EV5_EXC_ADDR (caller return PC), and main regs.
        HW_MTPR $31, EV5_ITB_IA
        HW_MTPR $31, EV5_DTB_IA
        MB
        SRL     $16, 14, $8
        SLL     $8, 14, $8
        HW_MTPR $8, EV5_PAL_BASE
        BIC     $16, 3, $8
        JMP     $31, ($8), 0

        .org    pal_nt_base + PALO_CALLPR + (NT_SSIR << 6)
        ; a0 = software interrupt level (1..15)
        AND     $16, 0x0F, $8
        BEQ     $8, 1f
        SUBQ    $8, 1, $8
        LDA     $9, 1($31)
        SLL     $9, $8, $9
        SLL     $9, 4, $9               ; EV5 SIRR<18:4>
        HW_MFPR $10, EV5_SIRR
        BIS     $10, $9, $10
        HW_MTPR $10, EV5_SIRR
1:      HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_CSIR << 6)
        ; a0 = software interrupt level (1..15)
        AND     $16, 0x0F, $8
        BEQ     $8, 1f
        SUBQ    $8, 1, $8
        LDA     $9, 1($31)
        SLL     $9, $8, $9
        SLL     $9, 4, $9
        HW_MFPR $10, EV5_SIRR
        BIC     $10, $9, $10
        HW_MTPR $10, EV5_SIRR
1:      HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_RFE << 6)
        BR      $31, nt_rfe_common

        .org    pal_nt_base + PALO_CALLPR + (NT_RETSYS << 6)
        BR      $31, nt_retsys_common

        .org    pal_nt_base + PALO_CALLPR + (NT_SWPCTX << 6)
        ; a0 = new NTCTX_* block, a1 = old NTCTX_* block (optional, 0 if none)
        BR      $31, nt_swpctx_common

        .org    pal_nt_base + PALO_CALLPR + (NT_SWPPROCESS << 6)
        ; a0 = new PTBR, a1 = new ASN
        HW_MTPR $16, PT_NT_PTBR
        AND     $17, 0x7F, $8
        HW_MTPR $8, PT_NT_ASN
        SLL     $8, 4, $9
        HW_MTPR $9, EV5_ITB_ASN
        SLL     $8, 57, $9
        HW_MTPR $9, EV5_DTB_ASN
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_RDMCES << 6)
        HW_MFPR $0, PT_NT_MCES
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_WRMCES << 6)
        HW_MTPR $16, PT_NT_MCES
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_TBIA << 6)
        HW_MTPR $31, EV5_ITB_IA
        HW_MTPR $31, EV5_DTB_IA
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_TBIS << 6)
        HW_MTPR $16, EV5_ITB_IS
        HW_MTPR $16, EV5_DTB_IS
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_DTBIS << 6)
        HW_MTPR $16, EV5_DTB_IS
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_TBISASN << 6)
        AND     $16, 0x7F, $8
        HW_MTPR $8, PT_NT_ASN
        SLL     $8, 4, $9
        HW_MTPR $9, EV5_ITB_ASN
        SLL     $8, 57, $9
        HW_MTPR $9, EV5_DTB_ASN
        HW_MTPR $31, EV5_ITB_IAP
        HW_MTPR $31, EV5_DTB_IAP
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_INITPCR << 6)
        HW_MTPR $16, PT_NT_PCR
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_RDPCR << 6)
        HW_MFPR $0, PT_NT_PCR
        HW_REI

        .org    pal_nt_base + PALO_CALLPR + (NT_RDTHREAD << 6)
        HW_MFPR $0, PT_NT_THREAD
        HW_REI

; =============================================================================
; 0x3000: PALO_CALLUNPR — Unprivileged CALL_PAL (0x80..0xBF, 64 bytes per slot)
; =============================================================================
        .org    pal_nt_base + PALO_CALLUNPR + ((NT_BPT & 0x3F) << 6)
        LDA     $8, 0x80($31)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_BUGCHK & 0x3F) << 6)
        LDA     $8, 0x81($31)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_CALLSYS & 0x3F) << 6)
        HW_MFPR $14, PT_NT_ENT_SYS
        HW_MFPR $8, EV5_EXC_ADDR
        HW_MFPR $9, EV5_ICM
        BEQ     $9, 1f                  ; Already kernel: preserve USP and KSP
        HW_MTPR $30, PT_NT_USP
        HW_MFPR $30, PT_NT_KSP
        HW_MTPR $31, EV5_ICM
        HW_MTPR $31, EV5_DTB_CM
1:      BIC     $14, 3, $14
        HW_MTPR $14, EV5_EXC_ADDR
        BIS     $8, $31, $26            ; return PC in $26 (ra)
        HW_REI

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_IMB & 0x3F) << 6)
        MB
        HW_REI

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_RDUNIQUE & 0x3F) << 6)
        HW_MFPR $0, PT_NT_TEB
        HW_REI

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_WRUNIQUE & 0x3F) << 6)
        HW_MTPR $16, PT_NT_TEB
        HW_REI

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_GENTRAP & 0x3F) << 6)
        LDA     $8, 0xAA($31)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_RDTEB & 0x3F) << 6)
        HW_MFPR $0, PT_NT_TEB
        HW_REI

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_KBPT & 0x3F) << 6)
        LDA     $8, 0xAC($31)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

        .org    pal_nt_base + PALO_CALLUNPR + ((NT_CALLKD & 0x3F) << 6)
        LDA     $8, 0xAD($31)
        HW_MFPR $9, EV5_EXC_ADDR
        BR      $31, nt_gen_fault_common

; =============================================================================
; Shared Return / Context-Switch Helpers (0x3C00..0x3FFF)
; =============================================================================
        .org    pal_nt_base + 0x3C00

nt_wrentry_common:
        CMPEQ   $16, 0, $8
        BNE     $8, 1f
        CMPEQ   $16, 1, $8
        BNE     $8, 2f
        CMPEQ   $16, 2, $8
        BNE     $8, 3f
        CMPEQ   $16, 3, $8
        BNE     $8, 4f
        HW_MTPR $17, PT_NT_ENT_GEN
        HW_REI
1:      HW_MTPR $17, PT_NT_ENT_INT
        HW_REI
2:      HW_MTPR $17, PT_NT_ENT_ARITH
        HW_REI
3:      HW_MTPR $17, PT_NT_ENT_MM
        HW_REI
4:      HW_MTPR $17, PT_NT_ENT_SYS
        HW_REI

nt_rfe_common:
        ; Restore from KTRAP_FRAME at $30 (SP)
        HW_LD/VIRT/QUAD $12, NTF_FIR($30)
        HW_LD/VIRT/QUAD $13, NTF_PSR($30)
        HW_LD/VIRT/QUAD $29, NTF_GP($30)
        HW_LD/VIRT/QUAD $26, NTF_RA($30)
        HW_LD/VIRT/QUAD $16, NTF_A0($30)
        HW_LD/VIRT/QUAD $17, NTF_A1($30)
        HW_LD/VIRT/QUAD $18, NTF_A2($30)
        HW_LD/VIRT/QUAD $8,  NTF_SP($30)
        SRL     $13, 3, $9
        AND     $9, 0x1F, $9
        HW_MTPR $9, PT_NT_IRQL
        HW_MTPR $9, EV5_IPL
        AND     $13, 0x03, $10          ; prev mode (0=K, 3=U)
        SLL     $10, 3, $10
        HW_MTPR $10, EV5_ICM
        HW_MTPR $10, EV5_DTB_CM
        BEQ     $10, 1f
        LDA     $9, NTF_SIZE($30)
        HW_MTPR $9, PT_NT_KSP
        BIS     $8, $31, $30            ; restore USP
        BR      $31, 2f
1:      BIS     $8, $31, $30            ; restore KSP
2:      BIC     $12, 3, $12
        HW_MTPR $12, EV5_EXC_ADDR
        HW_REI

nt_retsys_common:
        ; Return from CALLSYS to User mode at $26 (or a0 if non-zero)
        HW_MTPR $30, PT_NT_KSP
        HW_MFPR $30, PT_NT_USP
        LDA     $8, 0x18($31)           ; MODE_U (3 << 3)
        HW_MTPR $8, EV5_ICM
        HW_MTPR $8, EV5_DTB_CM
        BIC     $26, 3, $8
        HW_MTPR $8, EV5_EXC_ADDR
        HW_REI

nt_swpctx_common:
        ; a0 ($16) = new NTCTX_*, a1 ($17) = old NTCTX_* (or 0)
        BEQ     $17, 1f
        HW_ST/VIRT/QUAD $30, NTCTX_KSP($17)
        HW_MFPR $8, PT_NT_USP
        HW_ST/VIRT/QUAD $8, NTCTX_USP($17)
        HW_MFPR $8, PT_NT_PTBR
        HW_ST/VIRT/QUAD $8, NTCTX_PTBR($17)
        HW_MFPR $8, PT_NT_ASN
        HW_ST/VIRT/QUAD $8, NTCTX_ASN($17)
        HW_MFPR $8, PT_NT_TEB
        HW_ST/VIRT/QUAD $8, NTCTX_TEB($17)
        HW_MFPR $8, PT_NT_THREAD
        HW_ST/VIRT/QUAD $8, NTCTX_THREAD($17)
1:      HW_LD/VIRT/QUAD $30, NTCTX_KSP($16)
        HW_MTPR $30, PT_NT_KSP
        HW_LD/VIRT/QUAD $8, NTCTX_USP($16)
        HW_MTPR $8, PT_NT_USP
        HW_LD/VIRT/QUAD $8, NTCTX_PTBR($16)
        HW_MTPR $8, PT_NT_PTBR
        HW_LD/VIRT/QUAD $8, NTCTX_ASN($16)
        AND     $8, 0x7F, $8
        HW_MTPR $8, PT_NT_ASN
        SLL     $8, 4, $9
        HW_MTPR $9, EV5_ITB_ASN
        SLL     $8, 57, $9
        HW_MTPR $9, EV5_DTB_ASN
        HW_LD/VIRT/QUAD $8, NTCTX_TEB($16)
        HW_MTPR $8, PT_NT_TEB
        HW_LD/VIRT/QUAD $8, NTCTX_THREAD($16)
        HW_MTPR $8, PT_NT_THREAD
        HW_REI

        .org    pal_nt_base + 0x4000
pal_nt_end:
