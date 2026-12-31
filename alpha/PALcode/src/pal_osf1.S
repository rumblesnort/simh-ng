; pal_osf1.S: DEC OSF/1 (Digital UNIX / Tru64 / BSD / Linux) EV5/EV56 PALcode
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
;   [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EY-T132E-DP):
;            - Part II-B, Ch. 1: Processor Status (PS<3:0>: CM<3>, IPL<2:0>),
;              Memory Management, KSEG (0xFFFFFC00_00000000), Virtual Page Tables
;            - Part II-B, Ch. 2: HWPCB (ksp, usp, ptbr, pcc, asn, unique, flags),
;              Kernel Stack Frame (48 bytes: ps, pc, gp, a0, a1, a2)
;            - Part II-B, Ch. 3: OSF/1 PALcode Calls (0x00..0xAE) & Vector
;              Delivery (entInt, entArith, entMM, entIF, entUna, entSys)
;   [EV5HRM] Alpha 21164/21164A Hardware Reference Manual (EC-QAEQB-TE):
;            - Ch. 5: EV5 Trap/Interrupt Vectors, Shadow Registers, IBox/MBox IPRs
;   [PALSDG] PALcode System Design Guide (EC-QFGLC-TE):
;            - Ch. 5-7: OSF/1 PALcode flows, SWPCTX, TBI, 3-level PT walk
; =============================================================================

    .align 14                           ; 16 KB alignment required by EV5 PAL_BASE
PAL_OSF1_BASE:

; -----------------------------------------------------------------------------
; 0x0000: RESET
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_RESET
    BR      r31, con_reset

; -----------------------------------------------------------------------------
; 0x0080: IACCV -> Deliver to entMM(a0=EXC_ADDR, a1=ACV(1), a2=-1)
; Source: [AARM3] Part II-B Sec. 3.3
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_IACV
osf_iaccv:
    HW_MFPR r8, EV5_EXC_ADDR
    BIC     r8, 3, r8                   ; faulting VA
    HW_MTPR r8, EV5_ITB_IS              ; invalidate stale ITB entry
    MOV     OSF_MMCSR_ACV, r9           ; mmcsr = 1 (ACV)
    LI      r10, -1                     ; rw = -1 (execute fault)
    BR      r31, osf_deliver_mm_va

; -----------------------------------------------------------------------------
; 0x0100: INTR -> Deliver to entInt(a0=type, a1=vector, a2=sysdata)
; Source: [AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.1.1, 5.1.17
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_INTR
osf_intr:
    BR      r31, osf_intr_handler

; -----------------------------------------------------------------------------
; 0x0180: ITBM ([EV5HRM] Sec. 5.1.2-5.1.5; [AARM3] Part II-B Ch. 1)
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_ITBM
osf_itbm:
    BR      r31, osf_itbm_handler

; -----------------------------------------------------------------------------
; 0x0200: DTBM Single ([EV5HRM] Sec. 5.2.3-5.2.4)
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_DTBM
osf_dtbm:
    BR      r31, osf_dtbm_handler

; -----------------------------------------------------------------------------
; 0x0280: DTBM Double Miss ([EV5HRM] Sec. 5.2.3)
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_DTBM_D
osf_dtbm_d:
    BR      r31, osf_dtbm_double

; -----------------------------------------------------------------------------
; 0x0300: ALGN -> Deliver to entUna(a0=VA, a1=opcode, a2=Ra)
; Source: [AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.2.6 (MM_STAT)
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_ALGN
osf_algn:
    BR      r31, osf_algn_handler

; -----------------------------------------------------------------------------
; 0x0380: DFLT (ACV / FOR / FOW / BVA) -> Deliver to entMM
; Source: [AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.2.6
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_DFLT
osf_dflt:
    BR      r31, osf_dflt_handler

; -----------------------------------------------------------------------------
; 0x0400: MCHK ([EV5HRM] Sec. 5.1.21)
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_MCHK
osf_mchk:
    LI      r8, 0x0000000100000000
    HW_MTPR r8, EV5_HWINT_CLR
    HW_REI

; -----------------------------------------------------------------------------
; 0x0480: RSVI (OPCDEC) -> entIF(a0 = 4)
; Source: [AARM3] Part II-B Sec. 3.3
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_RSVI
osf_rsvi:
    ; [AARM3] Part II-B Sec. 3.3: entIF(OPCDEC) delivers PC of instruction AFTER faulting instr.
    HW_MFPR r8, EV5_EXC_ADDR
    ADDQ    r8, 4, r8
    HW_MTPR r8, EV5_EXC_ADDR
    MOV     OSF_IF_OPCDEC, r25
    BR      r31, osf_deliver_if

; -----------------------------------------------------------------------------
; 0x0500: TRAP (Arithmetic) -> entArith(a0=exc_sum, a1=exc_mask, a2=0)
; Source: [AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.1.12-5.1.13
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_TRAP
osf_arith:
    BR      r31, osf_deliver_arith

; -----------------------------------------------------------------------------
; 0x0580: FDIS -> entIF(a0 = 3)
; Source: [AARM3] Part II-B Sec. 3.3
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_FDIS
osf_fdis:
    MOV     OSF_IF_FEN, r25
    BR      r31, osf_deliver_if

; -----------------------------------------------------------------------------
; Out-of-line OSF/1 PALcode Core Routines (0x0600..0x1FFF)
; Source: [AARM3] Part II-B Ch. 1-3; [PALSDG] Ch. 5-7
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + 0x0600

; Helper: Push 48-byte OSF_FRAME onto Kernel Stack & switch CPU to Kernel Mode.
; Preserves/uses shadow registers r8..r14, r25:
;   r8  = PS / temp
;   r9  = EXC_ADDR (saved PC)
;   r10 = KSP base of new frame
;   r14 = Return link from BSR inside PALcode
osf_push_frame:
    HW_MFPR r13, EV5_EXC_ADDR
    BIC     r13, 3, r13
    HW_MTPR r13, PT_SCRATCH             ; Preserve caller PC across any stack DTBM
    HW_MFPR r8, PT_PS
    AND     r8, 0xF, r8                 ; r8 = current PS<3:0> (bit 3=CM, 2:0=IPL)
    AND     r8, 8, r11                  ; Came from User mode (bit 3 != 0)?
    BEQ     r11, 1f
    ; User -> Kernel transition: save USP (to PT_USP and HWPCB), switch to KSP, switch ICM/DTB_CM to K
    HW_MTPR sp, PT_USP
    HW_MFPR r11, PT_PCBB
    BEQ     r11, 2f
    HW_ST/VQ sp, OSF_PCB_USP(r11)
2:  HW_MFPR sp, PT_KSP
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
1:
    LDA     sp, -OSF_FRAME_SIZE(sp)
    ; Store architectural frame via virtual DTB translation (HW_ST/Q, bit 15=0).
    ; Write top & bottom slots first so both pages are in DTB before loading r8/r9.
    HW_ST/Q a2, OSF_FRM_A2(sp)
    HW_ST/Q a1, OSF_FRM_A1(sp)
    HW_ST/Q a0, OSF_FRM_A0(sp)
    HW_ST/Q gp, OSF_FRM_GP(sp)
    HW_MFPR r8, PT_PS
    AND     r8, 0xF, r8
    HW_ST/Q r8, OSF_FRM_PS(sp)
    HW_MFPR r9, PT_SCRATCH
    HW_ST/Q r9, OSF_FRM_PC(sp)
    HW_MFPR gp, PT_KGP                  ; Load Kernel GP ([AARM3] Part II-B Sec. 2.2)
    RET     (r14)

; Common vector delivery helpers ([AARM3] Part II-B Sec. 3.3)
; All helpers push the caller frame FIRST before setting a0..a2 (r16..r18)
; so RTI restores the interrupted context's original a0..a2 intact!
osf_deliver_mm_va:
    ; Expects r8=va, r9=mmcsr, r10=rw_flag
    HW_MFPR r11, PT_ENT_MM
    BEQ     r11, osf_mm_unhandled
    ; Invalidate stale TLB entries for faulting VA ([AARM3] Part II-B Sec. 3.3)
    HW_MTPR r8, EV5_ITB_IS
    HW_MTPR r8, EV5_DTB_IS
    HW_MTPR r8, PT_ESP                  ; Preserve across potential KSP DTBM
    HW_MTPR r9, PT_SSP
    MOV     r10, r25
    BSR     r14, osf_push_frame
    HW_MFPR r16, PT_ESP
    HW_MFPR r17, PT_SSP
    MOV     r25, r18
    HW_MFPR r8, PT_PS
    AND     r8, 7, r8                   ; Kernel mode (CM=0), keep IPL
    HW_MTPR r8, PT_PS
    HW_MFPR r9, PT_ENT_MM
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

osf_mm_unhandled:
    HW_MFPR a0, EV5_EXC_ADDR
    MOV     r8, a1
    MOV     r9, a2
    BR      r31, _srm_console_trap_halt

osf_deliver_if:
    ; Expects r25=IF code
    BSR     r14, osf_push_frame
    MOV     r25, r16
    HW_LD/Q r17, OSF_FRM_A0(sp)         ; gentrap/IF passes caller a0 in a1 ([AARM3])
    HW_MFPR r8, PT_PS
    AND     r8, 7, r8
    HW_MTPR r8, PT_PS
    HW_MFPR r9, PT_ENT_IF
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

osf_deliver_arith:
    BSR     r14, osf_push_frame
    HW_MFPR r16, EV5_EXC_SUM
    HW_MFPR r17, EV5_EXC_MASK
    HW_MTPR r31, EV5_EXC_SUM
    MOV     0, r18
    HW_MFPR r8, PT_PS
    AND     r8, 7, r8
    HW_MTPR r8, PT_PS
    HW_MFPR r9, PT_ENT_ARITH
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

osf_deliver_una:
    ; Expects r8=va, r9=mm_stat
    HW_MTPR r8, PT_ESP
    HW_MTPR r9, PT_SSP
    BSR     r14, osf_push_frame
    HW_MFPR r16, PT_ESP                 ; a0 = fault VA
    HW_MFPR r8, PT_SSP
    SRL     r8, 11, r17
    AND     r17, 0x3F, r17              ; a1 = faulting opcode
    SRL     r8, 6, r18
    AND     r18, 0x1F, r18              ; a2 = faulting Ra
    HW_MFPR r8, PT_PS
    AND     r8, 7, r8
    HW_MTPR r8, PT_PS
    HW_MFPR r9, PT_ENT_UNA
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

; Interrupt delivery ([AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.1.1, 5.1.17; [PYXIS] Ch. 3)
osf_intr_handler:
    HW_MFPR r25, EV5_INTID              ; Preserve INTID across osf_push_frame
    BSR     r14, osf_push_frame
    MOV     r25, r12                    ; r12 = highest pending hardware IPL (0..31)
    HW_MFPR r9, PT_ENT_INT
    BEQ     r9, osf_rti_handler         ; If entInt not registered, unwind frame & return
    ; Classify interrupt source type in r16 (a0) and vector/SCB in r17 (a1);
    ; clear only the EV5_HWINT_CLR bit(s) matching INTID so pending clock ticks
    ; are never silently dropped on simultaneous I/O, SW, or AST interrupts.
    CMPEQ   r12, 22, r8
    BNE     r8, 10f
    CMPEQ   r12, 31, r8
    BNE     r8, 11f
    CMPULT  r12, 20, r8
    BNE     r8, 12f
    ; Hardware I/O interrupt: dispatch to board-specific handler
    BR      r31, pal_board_osf_io_intr
10: ; Interval Clock (IPL 22 -> OSF/1 IPL 5): ack clock latch only
    LI      r8, 0x0000000048000000
    HW_MTPR r8, EV5_HWINT_CLR
    MOV     OSF_INT_CLK, r16
    LDA     r17, SCB_CLOCK(r31)
    MOV     5, r13
    BR      r31, 20f
11: ; Corrected Read Data / Machine Check (OSF/1 IPL 7): ack MCHK/SLI/CRD only
    LI      r8, 0x0000000300000000
    HW_MTPR r8, EV5_HWINT_CLR
    MOV     OSF_INT_MCRD, r16
    LDA     r17, SCB_MCHK(r31)
    MOV     7, r13
    BR      r31, 20f
12: ; Software / IPIR (keep IPL <= 2): clear matching EV5_SIRR<18:4> bit
    BEQ     r12, 13f
    CMPULE  r12, 15, r8
    BEQ     r8, 13f
    MOV     1, r8
    SLL     r8, r12, r8
    SLL     r8, 3, r8
    HW_MFPR r9, EV5_SIRR
    BIC     r9, r8, r9
    HW_MTPR r9, EV5_SIRR
13: MOV     OSF_INT_IPIR, r16
    LDA     r17, SCB_IPIR(r31)
    MOV     2, r13
20:
osf_intr_deliver:
    MOV     0, r18                      ; a2 = 0 (CPU/system parameter)
    ; Update hardware & software IPL to target interrupt IPL
    AND     r13, 7, r13
    HW_MTPR r13, PT_PS                  ; PS = Kernel (bit 3=0) | target OSF/1 IPL
    HW_MTPR r12, EV5_IPL                ; Hardware EV5 IPL = raised IPL
    HW_MFPR r9, PT_ENT_INT
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

; Unaligned fault handler -> entUna(a0=VA, a1=opcode, a2=Ra)
; Source: [AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.2.6 (MM_STAT<16:6>)
osf_algn_handler:
    HW_MFPR r8, EV5_VA                  ; faulting VA
    HW_MFPR r9, EV5_MM_STAT
    BR      r31, osf_deliver_una

; Data fault handler -> entMM(a0=VA, a1=mmcsr, a2=rw)
; Source: [AARM3] Part II-B Sec. 3.3; [EV5HRM] Sec. 5.2.6
osf_dflt_handler:
    HW_MFPR r8, EV5_VA                  ; VA
    HW_MTPR r8, EV5_ITB_IS              ; invalidate stale ITB entry
    HW_MTPR r8, EV5_DTB_IS              ; invalidate stale DTB entry
    HW_MFPR r11, EV5_MM_STAT
    AND     r11, 1, r10                 ; rw = 1 if Write, 0 if Read
    ; Map MM_STAT bits (<1>=ACV, <2>=FOR, <3>=FOW, <5>=BVA) -> OSF_MMCSR_*
    AND     r11, (1 << MM_STAT_ACV_V), r9
    BNE     r9, 1f
    AND     r11, (1 << MM_STAT_BVA_V), r9
    BNE     r9, 1f
    AND     r11, (1 << MM_STAT_FOR_V), r9
    BNE     r9, 2f
    AND     r11, (1 << MM_STAT_FOW_V), r9
    BNE     r9, 3f
    MOV     OSF_MMCSR_TNV, r9
    BR      r31, osf_deliver_mm_va
1:  MOV     OSF_MMCSR_ACV, r9
    BR      r31, osf_deliver_mm_va
2:  MOV     OSF_MMCSR_FOR, r9
    BR      r31, osf_deliver_mm_va
3:  MOV     OSF_MMCSR_FOW, r9
    BR      r31, osf_deliver_mm_va

; OSF/1 3-Level 8KB Page Table Walker for ITBM ([AARM3] Part II-B Ch. 1; [EV5HRM] Sec. 5.1)
osf_itbm_handler:
    HW_MFPR r8, EV5_EXC_ADDR
    BIC     r8, 3, r8
    ; Check KSEG (43-bit superpage VA<42:41> == 2)
    SRL     r8, 41, r9
    AND     r9, 3, r9
    CMPEQ   r9, 2, r10
    BNE     r10, 8f
    ; Walk 3-level PT from PT_PTBR (PFN -> PA = PFN << 13)
    HW_MFPR r11, PT_PTBR
    SLL     r11, 13, r11
    BEQ     r11, 9f
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 9f                     ; TNV -> entMM
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 9f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 9f
    AND     r12, 8, r9                  ; Check PTE_FOE (bit 3)
    BNE     r9, 10f
    ; Valid L3 PTE: fill ITB and return
    ; [AARM3] Part II-B Sec. 3.1: OSF/1 has two modes (Kernel/User). Digital UNIX /
    ; Tru64 encode user perms in ERE/EWE (bits 9/13), while Linux/BSD use URE/UWE
    ; (bits 11/15). Mirror ERE->URE so EV5 HW_MODE_U accepts both PTE conventions.
    LDA     r9, 0x0200(r31)
    AND     r12, r9, r9
    SLL     r9, 2, r9
    BIS     r12, r9, r12
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI
8:
    ZAPNOT  r8, 0x1F, r9
    SRL     r9, 13, r9
    SLL     r9, 32, r9
    LI      r10, 0x1111                 ; KRE|KWE|ASM|V
    BIS     r9, r10, r12
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI
9:  ; Deliver TNV on I-stream to entMM(a0=va, a1=TNV(0), a2=-1)
    MOV     OSF_MMCSR_TNV, r9
    LI      r10, -1
    BR      r31, osf_deliver_mm_va
10: ; Deliver FOE on I-stream to entMM(a0=va, a1=FOE(3), a2=-1)
    MOV     OSF_MMCSR_FOE, r9
    LI      r10, -1
    BR      r31, osf_deliver_mm_va

; OSF/1 Data TLB Miss Single/Double Handler ([AARM3] Part II-B Ch. 1; [EV5HRM] Sec. 5.2)
osf_dtbm_handler:
    HW_MFPR r8, EV5_VA
    BR      r31, osf_dtbm_walk_common
osf_dtbm_double:
    HW_MFPR r8, EV5_VA
osf_dtbm_walk_common:
    ; Check KSEG (43-bit superpage VA<42:41> == 2)
    SRL     r8, 41, r9
    AND     r9, 3, r9
    CMPEQ   r9, 2, r10
    BNE     r10, 8f
    ; Walk 3-level PT physically using PT_PTBR (PFN << 13)
    HW_MFPR r11, PT_PTBR
    SLL     r11, 13, r11
    BEQ     r11, 9f
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 9f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 9f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 9f
    ; Valid L3 PTE: write DTB_PTE first, then DTB_TAG!
    ; Mirror ERE/EWE (bits 9/13, 0x2200) -> URE/UWE (bits 11/15, 0x8800) for HW_MODE_U
    LDA     r9, 0x2200(r31)
    AND     r12, r9, r9
    SLL     r9, 2, r9
    BIS     r12, r9, r12
    HW_MTPR r12, EV5_DTB_PTE
    HW_MTPR r8, EV5_DTB_TAG
    HW_REI
8:
    ZAPNOT  r8, 0x1F, r9
    SRL     r9, 13, r9
    SLL     r9, 32, r9
    LI      r10, 0x1111                 ; KRE|KWE|ASM|V
    BIS     r9, r10, r12
    HW_MTPR r12, EV5_DTB_PTE
    HW_MTPR r8, EV5_DTB_TAG
    HW_REI
9:  ; Invalid page -> deliver entMM(a0=VA, a1=TNV(0), a2=MM_STAT<0>)
    MOV     OSF_MMCSR_TNV, r9
    HW_MFPR r10, EV5_MM_STAT
    AND     r10, 1, r10
    BR      r31, osf_deliver_mm_va

; OSF/1 SWPCTX (0x30): Swap Privileged Context ([AARM3] Part II-B Sec. 2.1, Sec. 3.2)
; Input: a0 (r16) = physical address of new HWPCB
osf_swpctx_handler:
    HW_MFPR r8, PT_PCBB                 ; r8 = current HWPCB PA
    MOV     r8, v0                      ; Return old PCBB in v0 ([AARM3] Part II-B Sec. 3.2)
    BEQ     r8, 1f
    HW_ST/VQ sp, OSF_PCB_KSP(r8)
    RPCC    r9
    SRL     r9, 32, r10
    ADDL    r9, r10, r9
    HW_ST/V r9, OSF_PCB_PCC(r8)         ; 32-bit PCC store (do not clobber ASN at +0x1C!)
1:
    HW_MTPR a0, PT_PCBB
    HW_LD/VQ sp, OSF_PCB_KSP(a0)
    HW_MTPR sp, PT_KSP
    HW_LD/VQ r9, OSF_PCB_USP(a0)
    HW_MTPR r9, PT_USP
    HW_MFPR r11, PT_PTBR                ; Save old PTBR for TLB flush check
    HW_LD/VQ r9, OSF_PCB_PTBR(a0)
    HW_MTPR r9, PT_PTBR
    SLL     r9, 13, r10
    HW_MTPR r10, PT_VMS_PTBR
    CMPEQ   r9, r11, r12                ; PTBR changed?
    HW_LD/VQ r9, OSF_PCB_UNIQUE(a0)
    HW_MTPR r9, PT_UNIQUE
    HW_LD/V r9, OSF_PCB_PCC(a0)
    RPCC    r10
    SUBL    r9, r10, r9
    SLL     r9, 32, r9
    HW_MTPR r9, EV5_CC
    HW_LD/V r9, OSF_PCB_ASN(a0)
    AND     r9, 0x7F, r9
    SLL     r9, 4, r10
    HW_MTPR r10, EV5_ITB_ASN
    SLL     r9, 57, r10
    HW_MTPR r10, EV5_DTB_ASN
    BEQ     r12, 2f                     ; If PTBR changed, flush process TLBs
    BNE     r9, 3f                      ; If ASN == 0, also flush process TLBs
2:
    HW_MTPR r31, EV5_ITB_IAP
    HW_MTPR r31, EV5_DTB_IAP
3:
    HW_LD/VQ r9, OSF_PCB_FLAGS(a0)
    AND     r9, 1, r10
    SLL     r10, ICSR_FPE_V, r10
    HW_MFPR r11, EV5_ICSR
    LI      r12, (1 << ICSR_FPE_V)
    BIC     r11, r12, r11
    BIS     r11, r10, r11
    HW_MTPR r11, EV5_ICSR
    HW_REI

; OSF/1 TBI (0x33): Translation Buffer Invalidate ([AARM3] Part II-B Sec. 3.2)
; a0: -2=tbia, -1=tbiap, 1=tbisi(a1), 2=tbisd(a1), 3=tbis(a1)
osf_tbi_handler:
    CMPEQ   a0, 1, r8
    BNE     r8, 1f
    CMPEQ   a0, 2, r8
    BNE     r8, 2f
    CMPEQ   a0, 3, r8
    BNE     r8, 3f
    ADDQ    a0, 1, r8
    BEQ     r8, 4f
    ; Default / -2: TBIA (invalidate all ITB + DTB)
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    HW_REI
1:  HW_MTPR a1, EV5_ITB_IS              ; 1 = tbisi
    HW_REI
2:  HW_MTPR a1, EV5_DTB_IS              ; 2 = tbisd
    HW_REI
3:  HW_MTPR a1, EV5_ITB_IS              ; 3 = tbis (both ITB & DTB)
    HW_MTPR a1, EV5_DTB_IS
    HW_REI
4:  HW_MTPR r31, EV5_ITB_IAP            ; -1 = tbiap
    HW_MTPR r31, EV5_DTB_IAP
    HW_REI

; OSF/1 WRFEN (0x2B) / CLRFEN (0xAE): update EV5_ICSR<FPE> & HWPCB.flags<0>
osf_wrfen_handler:
    AND     a0, 1, r8
    SLL     r8, ICSR_FPE_V, r9
    HW_MFPR r10, EV5_ICSR
    LI      r11, (1 << ICSR_FPE_V)
    BIC     r10, r11, r10
    BIS     r10, r9, r10
    HW_MTPR r10, EV5_ICSR
    HW_MFPR r12, PT_PCBB
    BEQ     r12, 1f
    HW_LD/VQ r10, OSF_PCB_FLAGS(r12)
    BIC     r10, 1, r10
    BIS     r10, r8, r10
    HW_ST/VQ r10, OSF_PCB_FLAGS(r12)
1:  HW_REI

osf_clrfen_handler:
    HW_MFPR r8, EV5_ICSR
    LI      r9, (1 << ICSR_FPE_V)
    BIC     r8, r9, r8
    HW_MTPR r8, EV5_ICSR
    HW_MFPR r12, PT_PCBB
    BEQ     r12, 1f
    HW_LD/VQ r10, OSF_PCB_FLAGS(r12)
    BIC     r10, 1, r10
    HW_ST/VQ r10, OSF_PCB_FLAGS(r12)
1:  HW_REI

osf_wrasn_handler:
    AND     a0, 0x7F, r8
    SLL     r8, 4, r9
    HW_MTPR r9, EV5_ITB_ASN
    SLL     r8, 57, r9
    HW_MTPR r9, EV5_DTB_ASN
    HW_MFPR r12, PT_PCBB
    BEQ     r12, 1f
    HW_ST/V r8, OSF_PCB_ASN(r12)
1:  HW_REI

; OSF/1 WRENT (0x34): Write Exception Entry Vector ([AARM3] Part II-B Sec. 3.2)
; a0 = handler VA, a1 = vector selector (0..5)
osf_wrent_handler:
    CMPEQ   a1, OSF_WRENT_INT, r8
    BNE     r8, 0f
    CMPEQ   a1, OSF_WRENT_ARITH, r8
    BNE     r8, 1f
    CMPEQ   a1, OSF_WRENT_MM, r8
    BNE     r8, 2f
    CMPEQ   a1, OSF_WRENT_IF, r8
    BNE     r8, 3f
    CMPEQ   a1, OSF_WRENT_UNA, r8
    BNE     r8, 4f
    CMPEQ   a1, OSF_WRENT_SYS, r8
    BNE     r8, 5f
    HW_REI
0:  HW_MTPR a0, PT_ENT_INT
    HW_REI
1:  HW_MTPR a0, PT_ENT_ARITH
    HW_REI
2:  HW_MTPR a0, PT_ENT_MM
    HW_REI
3:  HW_MTPR a0, PT_ENT_IF
    HW_REI
4:  HW_MTPR a0, PT_ENT_UNA
    HW_REI
5:  HW_MTPR a0, PT_ENT_SYS
    HW_REI

; OSF/1 SWPIPL (0x35): Swap IPL ([AARM3] Part II-B Sec. 3.2)
; Note: maps OSF/1 IPL 0..7 -> EV5 HW IPL: {0,1,2,20,21,22,23,31}
osf_swpipl_handler:
    HW_MFPR r8, PT_PS
    AND     r8, 7, v0                   ; Return prior OSF/1 IPL
    AND     r8, 8, r9                   ; Preserve CM bit (0)
    AND     a0, 7, r10
    BIS     r9, r10, r8
    HW_MTPR r8, PT_PS
    ; Compute EV5 HW IPL in r11 from OSF/1 IPL (r10):
    ;   0->0, 1->1, 2->2, 3->20, 4->21, 5->22, 6->23, 7->31
    CMPEQ   r10, 7, r12
    BNE     r12, 1f
    CMPULT  r10, 3, r12
    BNE     r12, 2f
    ADDQ    r10, 17, r11                ; 3..6 -> 20..23
    HW_MTPR r11, EV5_IPL
    HW_REI
1:  MOV     31, r11
    HW_MTPR r11, EV5_IPL
    HW_REI
2:  HW_MTPR r10, EV5_IPL
    HW_REI

; OSF/1 RTI (0x3F) & RETSYS (0x3D) ([AARM3] Part II-B Sec. 3.2)
; Frame on KSP: [ps(0), pc(8), gp(16), a0(24), a1(32), a2(40)]
osf_rti_handler:
    HW_LD/Q a2, OSF_FRM_A2(sp)
    HW_LD/Q a1, OSF_FRM_A1(sp)
    HW_LD/Q a0, OSF_FRM_A0(sp)
    HW_LD/Q gp, OSF_FRM_GP(sp)
    HW_LD/Q r8, OSF_FRM_PS(sp)          ; r8 = saved PS
    HW_LD/Q r9, OSF_FRM_PC(sp)          ; r9 = saved PC
    LDA     sp, OSF_FRAME_SIZE(sp)
    AND     r8, 0xF, r8
    AND     r8, 8, r10                  ; Returning to User Mode (PS<3>==1)?
    BEQ     r10, 1f
    ; Kernel -> User transition: IPL becomes 0, save KSP, load USP from HWPCB, set CM=User(3=MODE_U)
    MOV     8, r8                       ; PS = User (bit 3=1), IPL=0
    HW_MTPR r8, PT_PS
    HW_MTPR r31, EV5_IPL
    HW_MTPR sp, PT_KSP
    HW_MFPR r11, PT_PCBB
    BEQ     r11, 5f
    HW_ST/VQ sp, OSF_PCB_KSP(r11)
    HW_LD/VQ sp, OSF_PCB_USP(r11)
    BR      r31, 6f
5:  HW_MFPR sp, PT_USP
6:  MOV     HW_MODE_U, r11              ; OSF/1 User checks URE/UWE via EV5 User (mode 3)
    HW_MTPR r11, EV5_ICM
    HW_MTPR r11, EV5_DTB_CM
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI
1:  ; Returning to Kernel Mode
    HW_MTPR r8, PT_PS
    AND     r8, 7, r10
    CMPEQ   r10, 7, r12
    BNE     r12, 2f
    CMPULT  r10, 3, r12
    BNE     r12, 3f
    ADDQ    r10, 17, r11
    HW_MTPR r11, EV5_IPL
    BR      r31, 4f
2:  MOV     31, r11
    HW_MTPR r11, EV5_IPL
    BR      r31, 4f
3:  HW_MTPR r10, EV5_IPL
4:  BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

; OSF/1 URTI (0x92): User-mode fast return with 8-qword stack frame:
;   0x00(sp)=r28, 0x08(sp)=new_sp, 0x10(sp)=ps, 0x18(sp)=pc,
;   0x20(sp)=gp,  0x28(sp)=a0,     0x30(sp)=a1, 0x38(sp)=a2.
; OS QUIRK (Tru64 UNIX 5.1B libpthread): matches pal_ev6_osf1.S pal_urti_cont.
; Keep current privilege mode (user) and IPL unchanged.
osf_urti_handler:
    HW_LD/Q r10, 0x00(sp)               ; pre-touch frame (DTBM-safe)
    HW_LD/Q r10, 0x38(sp)
    HW_LD/Q r28, 0x00(sp)               ; r28
    HW_LD/Q r8,  0x08(sp)               ; new_sp
    HW_LD/Q r9,  0x18(sp)               ; pc
    HW_LD/Q gp,  0x20(sp)               ; gp
    HW_LD/Q a0,  0x28(sp)               ; a0
    HW_LD/Q a1,  0x30(sp)               ; a1
    HW_LD/Q a2,  0x38(sp)               ; a2
    LDA     sp,  0(r8)                  ; sp = new_sp
    BIC     r9,  3, r9                  ; ensure non-PAL return PC
    HW_MTPR r9,  EV5_EXC_ADDR
    HW_REI

osf_retsys_handler:
    HW_LD/Q gp, OSF_FRM_GP(sp)
    HW_LD/Q r9, OSF_FRM_PC(sp)          ; Restore PC, GP, pop 48B frame (preserve v0!)
    LDA     sp, OSF_FRAME_SIZE(sp)
    MOV     8, r8                       ; User mode PS (CM=1, IPL=0)
    HW_MTPR r8, PT_PS
    HW_MTPR r31, EV5_IPL
    HW_MTPR sp, PT_KSP
    HW_MFPR r11, PT_PCBB
    BEQ     r11, 1f
    HW_ST/VQ sp, OSF_PCB_KSP(r11)
    HW_LD/VQ sp, OSF_PCB_USP(r11)
    BR      r31, 2f
1:  HW_MFPR sp, PT_USP
2:  MOV     HW_MODE_U, r11
    HW_MTPR r11, EV5_ICM
    HW_MTPR r11, EV5_DTB_CM
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

osf_syscall_handler:
    ; Unprivileged CALL_PAL 0x83 (syscall): always enters Kernel via PT_ENT_SYS
    BSR     r14, osf_push_frame
    HW_MFPR r8, PT_PS
    AND     r8, 7, r8                   ; CM = 0 (Kernel), keep IPL
    HW_MTPR r8, PT_PS
    HW_MFPR r9, PT_ENT_SYS
    BIC     r9, 3, r9
    HW_MTPR r9, EV5_EXC_ADDR
    HW_REI

; -----------------------------------------------------------------------------
; OSF/1 Privileged CALL_PAL Vector Table (0x2000..0x2FC0)
; Source: [AARM3] Part II-B Sec. 3.2
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_CALLPR + (0x00 << 6)
    ; 0x00: halt
    BR      r31, _srm_halt_to_prompt

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x01 << 6)
    ; 0x01: cflush
    MB
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x02 << 6)
    ; 0x02: draina
    MB
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x09 << 6)
    ; 0x09: cserve
    BR      r31, _srm_cserve_dispatch

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x0A << 6)
    ; 0x0A: swppal
    BR      r31, con_swppal_exec

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x10 << 6)
    ; 0x10: rdmces
    HW_MFPR v0, PT_MCES
    AND     v0, 0x1F, v0
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x11 << 6)
    ; 0x11: wrmces (W1C bits <2:0>, RW bits <4:3>)
    HW_MFPR r8, PT_MCES
    AND     a0, 7, r9
    BIC     r8, r9, r8
    AND     r8, 7, r8
    AND     a0, 0x18, r9
    BIS     r8, r9, r8
    HW_MTPR r8, PT_MCES
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x13 << 6)
    ; 0x13: wrvirbnd
    HW_MTPR a0, PT_VIRBND
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x14 << 6)
    ; 0x14: wrsysptbr
    HW_MTPR a0, PT_SYSPTBR
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x2B << 6)
    ; 0x2B: wrfen
    BR      r31, osf_wrfen_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x2D << 6)
    ; 0x2D: wrvptptr
    HW_MTPR a0, EV5_IVPTBR
    HW_MTPR a0, EV5_MVPTBR
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x2E << 6)
    ; 0x2E: wrasn
    BR      r31, osf_wrasn_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x30 << 6)
    ; 0x30: swpctx
    BR      r31, osf_swpctx_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x31 << 6)
    ; 0x31: wrval
    HW_MTPR a0, PT_SYSVAL
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x32 << 6)
    ; 0x32: rdval
    HW_MFPR v0, PT_SYSVAL
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x33 << 6)
    ; 0x33: tbi
    BR      r31, osf_tbi_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x34 << 6)
    ; 0x34: wrent
    BR      r31, osf_wrent_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x35 << 6)
    ; 0x35: swpipl
    BR      r31, osf_swpipl_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x36 << 6)
    ; 0x36: rdps
    HW_MFPR v0, PT_PS
    AND     v0, 0xF, v0
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x37 << 6)
    ; 0x37: wrkgp
    HW_MTPR a0, PT_KGP
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x38 << 6)
    ; 0x38: wrusp (update both PT_USP and in-memory HWPCB so fork/exec see live USP)
    HW_MTPR a0, PT_USP
    HW_MFPR r8, PT_PCBB
    BEQ     r8, 1f
    HW_ST/VQ a0, OSF_PCB_USP(r8)
1:  HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x39 << 6)
    ; 0x39: wrperfmon
    HW_MTPR a0, EV5_PMCTR
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x3A << 6)
    ; 0x3A: rdusp (read live HWPCB USP when PCBB is set)
    HW_MFPR r8, PT_PCBB
    BEQ     r8, 1f
    HW_LD/VQ v0, OSF_PCB_USP(r8)
    HW_REI
1:  HW_MFPR v0, PT_USP
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x3C << 6)
    ; 0x3C: whami
    HW_MFPR v0, PT_WHAMI
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x3D << 6)
    ; 0x3D: retsys
    BR      r31, osf_retsys_handler

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x3E << 6)
    ; 0x3E: wtint
    MOV     0, v0
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLPR + (0x3F << 6)
    ; 0x3F: rti
    BR      r31, osf_rti_handler

; -----------------------------------------------------------------------------
; OSF/1 Unprivileged CALL_PAL Vector Table (0x3000..0x3FC0)
; Source: [AARM3] Part II-B Sec. 3.1
; -----------------------------------------------------------------------------
    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x00 << 6)
    ; 0x80: bpt
    MOV     OSF_IF_BPT, r25
    BR      r31, osf_deliver_if

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x01 << 6)
    ; 0x81: bugchk
    MOV     OSF_IF_BUGCHK, r25
    BR      r31, osf_deliver_if

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x03 << 6)
    ; 0x83: callsys / syscall
    BR      r31, osf_syscall_handler

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x06 << 6)
    ; 0x86: imb
    MB
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x12 << 6)
    ; 0x92: urti (Tru64 UNIX 5.1B 8-qword user-mode fast return)
    BR      r31, osf_urti_handler

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x1E << 6)
    ; 0x9E: rdunique (read live HWPCB UNIQUE when PCBB is set)
    HW_MFPR r8, PT_PCBB
    BEQ     r8, 1f
    HW_LD/VQ v0, OSF_PCB_UNIQUE(r8)
    HW_REI
1:  HW_MFPR v0, PT_UNIQUE
    HW_REI

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x1F << 6)
    ; 0x9F: wrunique (update both PT_UNIQUE and in-memory HWPCB)
    HW_MTPR a0, PT_UNIQUE
    HW_MFPR r8, PT_PCBB
    BEQ     r8, 1f
    HW_ST/VQ a0, OSF_PCB_UNIQUE(r8)
1:  HW_REI

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x2A << 6)
    ; 0xAA: gentrap -> entIF(a0=2, a1=caller_a0)
    MOV     OSF_IF_GENTRAP, r25
    BR      r31, osf_deliver_if

    .org PAL_OSF1_BASE + PALO_CALLUNPR + (0x2E << 6)
    ; 0xAE: clrfen
    BR      r31, osf_clrfen_handler

    .org PAL_OSF1_BASE + 0x4000
PAL_OSF1_END:
