; pal_vms.S: OpenVMS Alpha EV5/EV56 PALcode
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
;            - Part II-A, Ch. 2: OpenVMS CALL_PAL Instructions (0x00..0xAE)
;            - Part II-A, Ch. 3: Memory Management, Virtual Translation, PROBE
;            - Part II-A, Ch. 4: Process Structure (HWPCB, SWPCTX), ASTs
;            - Part II-A, Ch. 5: Exceptions & Interrupts (PS, SCB, Stack Frames, REI)
;   [EV5HRM] Alpha 21164/21164A Hardware Reference Manual (EC-QAEQB-TE):
;            - Ch. 5: EV5 Hardware Trap Vectors & IBox/MBox IPRs
;   [PALSDG] PALcode System Design Guide (EC-QFGLC-TE):
;            - Ch. 5-7: OpenVMS PALcode flows & atomic queue ops (HW_LD_L/HW_ST_C)
; =============================================================================

    .align 14                           ; 16 KB alignment required by EV5 PAL_BASE
PAL_VMS_BASE:

; -----------------------------------------------------------------------------
; Hardware Trap & Interrupt Entry Vectors (0x0000..0x0580)
; Source: [EV5HRM] Table 5-3; [AARM3] Part II-A Ch. 5
; -----------------------------------------------------------------------------
    .org PAL_VMS_BASE + PALO_RESET
    BR      r31, con_reset

    .org PAL_VMS_BASE + PALO_IACV
    BR      r31, vms_iaccv_handler

    .org PAL_VMS_BASE + PALO_INTR
    BR      r31, vms_intr_handler

    .org PAL_VMS_BASE + PALO_ITBM
    BR      r31, vms_itbm_handler

    .org PAL_VMS_BASE + PALO_DTBM
    BR      r31, vms_dtbm_handler

    .org PAL_VMS_BASE + PALO_DTBM_D
    BR      r31, vms_dtbm_handler

    .org PAL_VMS_BASE + PALO_ALGN
    BR      r31, vms_algn_handler

    .org PAL_VMS_BASE + PALO_DFLT
    BR      r31, vms_dflt_handler

    .org PAL_VMS_BASE + PALO_MCHK
    LDA     r8, SCB_MCHK(r31)
    MOV     31, r9
    BR      r31, vms_post_scb_kernel

    .org PAL_VMS_BASE + PALO_RSVI
    LDA     r8, SCB_RSVI(r31)
    BR      r31, vms_post_scb_same_ipl

    .org PAL_VMS_BASE + PALO_TRAP
    HW_MFPR r9, EV5_EXC_SUM
    HW_MFPR r10, EV5_EXC_MASK
    HW_MTPR r31, EV5_EXC_SUM
    LDA     r8, SCB_ARITH(r31)
    BR      r31, vms_post_scb_fault_same_ipl

    .org PAL_VMS_BASE + PALO_FDIS
    LDA     r8, SCB_FDIS(r31)
    BR      r31, vms_post_scb_same_ipl

; -----------------------------------------------------------------------------
; Out-of-line VMS PAL Core Helpers (0x0600..0x1FFF)
; Source: [AARM3] Part II-A Ch. 2-5
; -----------------------------------------------------------------------------
    .org PAL_VMS_BASE + 0x0600

; Push 64-byte OpenVMS Exception Stack Frame (R2..R7, PC, PS) onto target mode stack
; Inputs:
;   r8  = SCB vector offset (byte offset from PT_SCBB)
;   r9  = Target new IPL (0..31)
;   r10 = Target new Mode (0=K, 1=E, 2=S, 3=U)
; Preserves R2..R7 via stack frame before vectoring cleanly to SCB[r8].
vms_post_scb_full:
    HW_MTPR r31, PT_KGP
vms_post_scb_common:
    ; Preserve inputs & EXC_ADDR in OSF-reserved PALtemps (unused in VMS mode)
    ; so nested DTB misses on virtual stack frame writes cannot clobber them.
    HW_MTPR r8, PT_ENT_UNA              ; SCB offset
    HW_MTPR r9, PT_ENT_IF               ; Target IPL
    HW_MTPR r10, PT_ENT_SYS             ; Target mode<1:0> | PS<IP> in bit 2
    AND     r10, 3, r10                 ; Extract target mode (0..3)
    HW_MFPR r13, EV5_EXC_ADDR
    BIC     r13, 3, r13
    HW_MTPR r13, PT_ENT_MM              ; Caller PC

    HW_MFPR r11, PT_PS                  ; r11 = old PS
    SRL     r11, 3, r12
    AND     r12, 3, r12                 ; r12 = old mode (0..3)
    ; Save old stack pointer if changing modes (r12 != r10)
    CMPEQ   r12, r10, r13
    BNE     r13, 5f
    CMPEQ   r12, 0, r13
    BNE     r13, 1f
    CMPEQ   r12, 1, r13
    BNE     r13, 2f
    CMPEQ   r12, 2, r13
    BNE     r13, 3f
    HW_MTPR sp, PT_USP
    BR      r31, 4f
1:  HW_MTPR sp, PT_KSP
    BR      r31, 4f
2:  HW_MTPR sp, PT_ESP
    BR      r31, 4f
3:  HW_MTPR sp, PT_SSP
4:  ; Load SP for target mode (r10)
    CMPEQ   r10, 0, r13
    BNE     r13, 11f
    CMPEQ   r10, 1, r13
    BNE     r13, 12f
    CMPEQ   r10, 2, r13
    BNE     r13, 13f
    HW_MFPR sp, PT_USP
    BR      r31, 5f
11: HW_MFPR sp, PT_KSP
    BR      r31, 5f
12: HW_MFPR sp, PT_ESP
    BR      r31, 5f
13: HW_MFPR sp, PT_SSP
5:
    ; Translate aligned target frame VA (r12) using target mode (r10) -> PA (r11)
    ; BEFORE modifying sp or EV5_ICM/EV5_DTB_CM, so nested DTBM faults cannot read
    ; stale PT_PS (old mode) or clobber PT_ENT_* with a PALcode EXC_ADDR.
    AND     sp, 0x3F, r12               ; align offset bytes
    HW_MTPR r12, PT_ENT_INT
    BIC     sp, 0x3F, r12
    LDA     r12, -VMS_FRAME_SIZE(r12)
    BSR     r14, vms_post_scb_stack_va_to_pa
    MOV     r12, sp                     ; commit new aligned target SP after validation
    HW_ST/VQ r2, VMS_FRM_R2(r11)
    HW_ST/VQ r3, VMS_FRM_R3(r11)
    HW_ST/VQ r4, VMS_FRM_R4(r11)
    HW_ST/VQ r5, VMS_FRM_R5(r11)
    HW_ST/VQ r6, VMS_FRM_R6(r11)
    HW_ST/VQ r7, VMS_FRM_R7(r11)
    HW_MFPR r13, PT_ENT_MM
    HW_ST/VQ r13, VMS_FRM_PC(r11)
    HW_MFPR r14, PT_PS
    HW_MFPR r12, PT_ENT_INT
    SLL     r12, 56, r12
    BIS     r14, r12, r14
    HW_ST/VQ r14, VMS_FRM_PS(r11)       ; old PS | (SPA << 56) saved in frame
    SLL     r10, 3, r13
    HW_MTPR r13, EV5_ICM
    HW_MTPR r13, EV5_DTB_CM
    HW_MFPR r8, PT_ENT_UNA
    HW_MFPR r9, PT_ENT_IF
    HW_MFPR r10, PT_ENT_SYS
    ; Build new PS = (new_ipl << 8) | (new_mode << 3) | new_ip (SPA=0, SW=0)
    SLL     r9, 8, r12
    AND     r10, 3, r13
    SLL     r13, 3, r13
    BIS     r12, r13, r12
    AND     r10, 4, r13
    BIS     r12, r13, r12
    HW_MTPR r12, PT_PS
    HW_MTPR r9, EV5_IPL
    ; Read SCB entry at PT_SCBB + r8: Q0 = handler PC -> r2, Q1 = parameter -> r3
    HW_MFPR r11, PT_SCBB
    ADDQ    r11, r8, r11
    HW_LD/VQ r12, 0(r11)                ; Vector PC
    MOV     r12, r2                     ; Vector PC -> R2 per [AARM3] Part II-A Sec. 5.3
    HW_LD/VQ r3, 8(r11)                 ; Vector parameter -> R3 per [AARM3] Part II-A Sec. 5.3
    HW_MFPR r13, PT_KGP
    BEQ     r13, 6f
    HW_MTPR r31, PT_KGP
    HW_MFPR r4, PT_ENT_ARITH
    MOV     r25, r5
6:
    BIC     r12, 3, r12
    HW_MTPR r12, EV5_EXC_ADDR
    HW_REI

vms_post_scb_fault_same_ipl:
    ; Inputs: r8 = SCB offset, r9 = handler R4, r10 = handler R5 (caller R4/R5 preserved)
    HW_MTPR r9, PT_ENT_ARITH
    MOV     r10, r25
    MOV     1, r11
    HW_MTPR r11, PT_KGP
    HW_MFPR r9, PT_PS
    SRL     r9, 8, r9
    AND     r9, 0x1F, r9
    MOV     0, r10
    BR      r31, vms_post_scb_common

vms_post_scb_kernel:
    MOV     4, r10                      ; Kernel mode (0) + PS<IP> (bit 2 = 4)
    BR      r31, vms_post_scb_full

vms_post_scb_same_ipl:
    HW_MFPR r9, PT_PS
    SRL     r9, 8, r9
    AND     r9, 0x1F, r9
    MOV     0, r10
    BR      r31, vms_post_scb_full

; OpenVMS REI (0x92): Return from Exception or Interrupt ([AARM3] Part II-A Sec. 5.5)
vms_rei_handler:
    MOV     sp, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    LDA     r10, 0x1FFF(r31)
    AND     sp, r10, r10
    LDA     r13, 0x1FC0(r31)
    CMPULE  r10, r13, r10
    BEQ     r10, 20f
    ; Validate target PS before mutating R2..R7 or SP ([AARM3] Part II-A Sec. 5.5)
    HW_LD/VQ r9, VMS_FRM_PS(r11)         ; target PS
    BSR     r14, vms_rei_check_ps
    HW_LD/VQ r2, VMS_FRM_R2(r11)
    HW_LD/VQ r3, VMS_FRM_R3(r11)
    HW_LD/VQ r4, VMS_FRM_R4(r11)
    HW_LD/VQ r5, VMS_FRM_R5(r11)
    HW_LD/VQ r6, VMS_FRM_R6(r11)
    HW_LD/VQ r7, VMS_FRM_R7(r11)
    HW_LD/VQ r8, VMS_FRM_PC(r11)         ; saved PC
    BR      r31, 21f
20: ; Slow path: frame crosses 8KB page boundary; translate & validate PS first
    ADDQ    sp, VMS_FRM_PS, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r9, 0(r11)
    BSR     r14, vms_rei_check_ps
    ADDQ    sp, VMS_FRM_PC, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r8, 0(r11)
    MOV     sp, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r2, 0(r11)
    ADDQ    sp, VMS_FRM_R3, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r3, 0(r11)
    ADDQ    sp, VMS_FRM_R4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r4, 0(r11)
    ADDQ    sp, VMS_FRM_R5, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r5, 0(r11)
    ADDQ    sp, VMS_FRM_R6, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r6, 0(r11)
    ADDQ    sp, VMS_FRM_R7, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r7, 0(r11)
21:
    LDA     sp, VMS_FRAME_SIZE(sp)
    SRL     r9, 56, r10                 ; Saved PS on stack holds SPA<61:56>
    AND     r10, 0x3F, r10
    ADDQ    sp, r10, sp                 ; undo saved PS<SPA> pre-alignment
    HW_MFPR r11, PT_PS
    ; Determine current mode & target mode
    SRL     r11, 3, r11
    AND     r11, 3, r11                 ; cur_mode
    SRL     r9, 3, r12
    AND     r12, 3, r12                 ; new_mode
    CMPEQ   r11, r12, r13
    BNE     r13, 5f
    ; Save current SP, load new SP
    CMPEQ   r11, 0, r13
    BNE     r13, 1f
    CMPEQ   r11, 1, r13
    BNE     r13, 2f
    CMPEQ   r11, 2, r13
    BNE     r13, 3f
    HW_MTPR sp, PT_USP
    BR      r31, 4f
1:  HW_MTPR sp, PT_KSP
    BR      r31, 4f
2:  HW_MTPR sp, PT_ESP
    BR      r31, 4f
3:  HW_MTPR sp, PT_SSP
4:
    CMPEQ   r12, 0, r13
    BNE     r13, 11f
    CMPEQ   r12, 1, r13
    BNE     r13, 12f
    CMPEQ   r12, 2, r13
    BNE     r13, 13f
    HW_MFPR sp, PT_USP
    BR      r31, 5f
11: HW_MFPR sp, PT_KSP
    BR      r31, 5f
12: HW_MFPR sp, PT_ESP
    BR      r31, 5f
13: HW_MFPR sp, PT_SSP
5:
    ; Restore new PS, IPL, ICM, DTB_CM
    LI      r10, 0x3F
    SLL     r10, 56, r10
    BIC     r9, r10, r9                 ; clear PS<SPA> in restored PS
    HW_MTPR r9, PT_PS
    SRL     r9, 8, r10
    AND     r10, 0x1F, r10
    HW_MTPR r10, EV5_IPL
    SLL     r12, 3, r13
    HW_MTPR r13, EV5_ICM
    HW_MTPR r13, EV5_DTB_CM
    BIC     r8, 3, r8
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

; Validate target OpenVMS PS in r9 ([AARM3] Part II-A Sec. 5.5):
; Preserves r9, r11, r12, r13, r14; clobbers r10, r25.
; On illegal target PS: backs up EXC_ADDR to CALL_PAL REI and posts SCB_RSVO.
vms_rei_check_ps:
    LI      r10, 0xC0FFFFFFFFFFE0E0     ; MBZ bits <63:62>, <55:13>, <7:5>
    AND     r9, r10, r10
    BNE     r10, vms_rei_rsvo
    HW_MFPR r10, PT_PS
    SRL     r10, 3, r10
    AND     r10, 3, r10                 ; cur_mode
    SRL     r9, 3, r25
    AND     r25, 3, r25                 ; new_mode
    CMPULT  r25, r10, r10               ; new_mode < cur_mode (privilege escalation)?
    BNE     r10, vms_rei_rsvo
    BEQ     r25, 1f                     ; Kernel target may have IPL != 0 / IP != 0
    LI      r10, 0x1F04                 ; Non-kernel target requires IPL == 0 and IP == 0
    AND     r9, r10, r10
    BNE     r10, vms_rei_rsvo
1:  RET     (r14)

vms_rei_rsvo:
    HW_MFPR r10, EV5_EXC_ADDR
    BIC     r10, 3, r10
    SUBQ    r10, 4, r10                 ; Fault PC = CALL_PAL REI
    HW_MTPR r10, EV5_EXC_ADDR
    LDA     r8, SCB_RSVO(r31)
    BR      r31, vms_post_scb_same_ipl

; OpenVMS Trap / Fault / Interrupt Handlers
vms_iaccv_handler:
    HW_MFPR r9, EV5_EXC_ADDR
    BIC     r9, 3, r9                   ; r4_arg = faulting VA
    HW_MTPR r9, EV5_ITB_IS              ; invalidate stale ITB entry
    LI      r10, -1                     ; r5_arg = -1 (I-stream MMF)
    LDA     r8, SCB_ACV(r31)
    BR      r31, vms_post_scb_fault_same_ipl

vms_dflt_handler:
    HW_MFPR r9, EV5_VA                  ; r4_arg = faulting VA
    HW_MTPR r9, EV5_ITB_IS
    HW_MTPR r9, EV5_DTB_IS
    HW_MFPR r11, EV5_MM_STAT
    AND     r11, 1, r10                 ; r5_arg = write flag
    AND     r11, (1 << MM_STAT_ACV_V), r12
    BNE     r12, 1f
    AND     r11, (1 << MM_STAT_FOR_V), r12
    BNE     r12, 2f
    AND     r11, (1 << MM_STAT_FOW_V), r12
    BNE     r12, 3f
    LDA     r8, SCB_TNV(r31)
    BR      r31, vms_post_scb_fault_same_ipl
1:  LDA     r8, SCB_ACV(r31)
    BR      r31, vms_post_scb_fault_same_ipl
2:  LDA     r8, SCB_FOR(r31)
    BR      r31, vms_post_scb_fault_same_ipl
3:  LDA     r8, SCB_FOW(r31)
    BR      r31, vms_post_scb_fault_same_ipl

vms_intr_handler:
    HW_MFPR r9, EV5_INTID               ; r9 = highest pending IPL
    CMPEQ   r9, 2, r8
    BEQ     r8, 9f
    HW_MFPR r10, EV5_SIRR
    AND     r10, 0x20, r10              ; Level 2 software interrupt (SIRR<5>) takes priority over AST
    BNE     r10, 12f
    BR      r31, 10f                    ; AST interrupt
9:
    CMPEQ   r9, 22, r8
    BNE     r8, 11f                     ; Interval Clock
    CMPULT  r9, 16, r8
    BNE     r8, 12f                     ; Software interrupt (SISR 1..15)
    ; Hardware I/O IRQ: dispatch to board-specific handler (do not clear clock latch)
    BR      r31, pal_board_vms_io_intr
10: ; Deliver AST for highest enabled pending mode -> SCB 0x240 + 0x10*mode
    HW_MFPR r13, EV5_ASTRR
    HW_MFPR r11, EV5_ASTEN
    AND     r13, r11, r10
    AND     r10, 1, r12
    BNE     r12, 20f
    AND     r10, 2, r12
    BNE     r12, 21f
    AND     r10, 4, r12
    BNE     r12, 22f
    BIC     r13, 8, r13
    HW_MTPR r13, EV5_ASTRR
    LDA     r8, SCB_UAST(r31)
    BR      r31, vms_post_scb_kernel
20: BIC     r13, 1, r13
    HW_MTPR r13, EV5_ASTRR
    LDA     r8, SCB_KAST(r31)
    BR      r31, vms_post_scb_kernel
21: BIC     r13, 2, r13
    HW_MTPR r13, EV5_ASTRR
    LDA     r8, SCB_EAST(r31)
    BR      r31, vms_post_scb_kernel
22: BIC     r13, 4, r13
    HW_MTPR r13, EV5_ASTRR
    LDA     r8, SCB_SAST(r31)
    BR      r31, vms_post_scb_kernel
11: ; [AARM3] Part II-A Sec. 2.18 / Sec. 5.4: Ack clock interrupt latch only,
    ; advance the 64-bit monotonic System Cycle Counter (RSCC) on every 1024 Hz
    ; interval clock tick so 32-bit PCC<31:0> wrap-arounds are never missed,
    ; then ack the board-specific RTC Reg C before dispatching SCB_CLOCK (0x600).
    LI      r8, 0x0000000048000000
    HW_MTPR r8, EV5_HWINT_CLR
    RPCC    r8
    ZAPNOT  r8, 0x0F, r8
    LI      r10, vms_scc_state
    HW_LD/VQ r11, 0(r10)
    ZAPNOT  r11, 0x0F, r12
    SRL     r11, 32, r11
    CMPULT  r8, r12, r13
    ADDQ    r11, r13, r11
    SLL     r11, 32, r11
    BIS     r11, r8, r11
    HW_ST/VQ r11, 0(r10)
    BR      r31, pal_board_vms_clock_ack
12: ; Software interrupt vector = SCB_SISR0 (0x500) + ipl*16
    SLL     r9, 4, r8
    LDA     r10, SCB_SISR0(r31)
    ADDQ    r8, r10, r8
    ; Clear pending bit in EV5_SIRR<18:4> (level L is bit L+3 = (1<<L)<<3)
    MOV     1, r10
    SLL     r10, r9, r10
    SLL     r10, 3, r10
    HW_MFPR r11, EV5_SIRR
    BIC     r11, r10, r11
    HW_MTPR r11, EV5_SIRR
    BR      r31, vms_post_scb_kernel

vms_itbm_handler:
    HW_MFPR r8, EV5_EXC_ADDR
    BIC     r8, 3, r8
    SRL     r8, 41, r9
    AND     r9, 3, r9
    CMPEQ   r9, 2, r10
    BNE     r10, 8f
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, 11f
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 7f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 7f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 6f
    AND     r12, 8, r9                  ; Check PTE_FOE (bit 3)
    BNE     r9, 10f
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI
8:
    ZAPNOT  r8, 0x1F, r9
    SRL     r9, 13, r9
    SLL     r9, 32, r9
    LI      r10, 0x1111
    BIS     r9, r10, r12
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI
7:  ; L1/L2 PTE invalid: ACV if KRE==0, TNV if KRE==1 ([AARM3] Part II-A Sec. 3.8)
    SRL     r12, 8, r11
    AND     r11, 1, r11
    BEQ     r11, 11f
    BR      r31, 9f
6:  ; L3 PTE invalid: ACV if mode read-enable==0, TNV if ==1
    HW_MFPR r9, PT_PS
    SRL     r9, 3, r9
    AND     r9, 3, r9
    ADDQ    r9, 8, r9
    SRL     r12, r9, r11
    AND     r11, 1, r11
    BEQ     r11, 11f
9:
    MOV     r8, r9
    LI      r10, -1
    LDA     r8, SCB_TNV(r31)
    BR      r31, vms_post_scb_fault_same_ipl
11:
    MOV     r8, r9
    LI      r10, -1
    LDA     r8, SCB_ACV(r31)
    BR      r31, vms_post_scb_fault_same_ipl
10:
    MOV     r8, r9
    LI      r10, -1
    LDA     r8, SCB_FOE(r31)
    BR      r31, vms_post_scb_fault_same_ipl

vms_dtbm_handler:
    HW_MFPR r8, EV5_VA
    SRL     r8, 41, r9
    AND     r9, 3, r9
    CMPEQ   r9, 2, r10
    BNE     r10, 8f
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, 11f
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 7f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 7f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, 6f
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
7:  ; L1/L2 PTE invalid: ACV if KRE==0, TNV if KRE==1
    SRL     r12, 8, r11
    AND     r11, 1, r11
    BEQ     r11, 11f
    BR      r31, 9f
6:  ; L3 PTE invalid: ACV if mode read/write-enable==0, TNV if ==1
    HW_MFPR r9, PT_PS
    SRL     r9, 3, r9
    AND     r9, 3, r9
    ADDQ    r9, 8, r9
    HW_MFPR r10, EV5_MM_STAT
    AND     r10, 1, r10
    SLL     r10, 2, r10
    ADDQ    r9, r10, r9
    SRL     r12, r9, r11
    AND     r11, 1, r11
    BEQ     r11, 11f
9:
    MOV     r8, r9
    HW_MFPR r10, EV5_MM_STAT
    AND     r10, 1, r10
    LDA     r8, SCB_TNV(r31)
    BR      r31, vms_post_scb_fault_same_ipl
11:
    MOV     r8, r9
    HW_MFPR r10, EV5_MM_STAT
    AND     r10, 1, r10
    LDA     r8, SCB_ACV(r31)
    BR      r31, vms_post_scb_fault_same_ipl

; -----------------------------------------------------------------------------
; OpenVMS Privileged CALL_PAL Table (0x2000..0x2FC0)
; Source: [AARM3] Part II-A Ch. 2 & Ch. 4
; -----------------------------------------------------------------------------
    .org PAL_VMS_BASE + PALO_CALLPR + (0x00 << 6)
    BR      r31, _srm_halt_to_prompt     ; 0x00 HALT

    .org PAL_VMS_BASE + PALO_CALLPR + (0x01 << 6)
    MB                                   ; 0x01 CFLUSH
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x02 << 6)
    MB                                   ; 0x02 DRAINA
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x03 << 6)
    ; 0x03 LDQP: r0 = *(uint64 *)a0 (physical quadword load)
    BIC     a0, 7, r8
    HW_LD/VQ v0, 0(r8)
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x04 << 6)
    ; 0x04 STQP: *(uint64 *)a0 = a1 (physical quadword store)
    BIC     a0, 7, r8
    HW_ST/VQ a1, 0(r8)
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x05 << 6)
    BR      r31, vms_swpctx_handler      ; 0x05 SWPCTX

    .org PAL_VMS_BASE + PALO_CALLPR + (0x06 << 6)
    HW_MFPR v0, EV5_ITB_ASN              ; 0x06 MFPR_ASN (EV5_ITB_ASN<10:4>; EV5_DTB_ASN is WO)
    SRL     v0, 4, v0
    AND     v0, 0x7F, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x07 << 6)
    BR      r31, vms_mtpr_asten_handler  ; 0x07 MTPR_ASTEN

    .org PAL_VMS_BASE + PALO_CALLPR + (0x08 << 6)
    BR      r31, vms_mtpr_astsr_handler  ; 0x08 MTPR_ASTSR

    .org PAL_VMS_BASE + PALO_CALLPR + (0x09 << 6)
    BR      r31, _srm_cserve_dispatch    ; 0x09 CSERVE

    .org PAL_VMS_BASE + PALO_CALLPR + (0x0A << 6)
    BR      r31, con_swppal_exec         ; 0x0A SWPPAL

    .org PAL_VMS_BASE + PALO_CALLPR + (0x0B << 6)
    HW_MFPR v0, EV5_ICSR                 ; 0x0B MFPR_FEN
    SRL     v0, ICSR_FPE_V, v0
    AND     v0, 1, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x0C << 6)
    BR      r31, vms_mtpr_fen_handler    ; 0x0C MTPR_FEN

    .org PAL_VMS_BASE + PALO_CALLPR + (0x0D << 6)
    HW_REI                               ; 0x0D MTPR_IPIR (UP no-op)

    .org PAL_VMS_BASE + PALO_CALLPR + (0x0E << 6)
    HW_MFPR v0, PT_PS                    ; 0x0E MFPR_IPL
    SRL     v0, 8, v0
    AND     v0, 0x1F, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x0F << 6)
    BR      r31, vms_mtpr_ipl_handler    ; 0x0F MTPR_IPL

    .org PAL_VMS_BASE + PALO_CALLPR + (0x10 << 6)
    HW_MFPR v0, PT_MCES                  ; 0x10 MFPR_MCES
    AND     v0, 0x1F, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x11 << 6)
    HW_MFPR r8, PT_MCES                  ; 0x11 MTPR_MCES
    AND     a0, 7, r9
    BIC     r8, r9, r8
    AND     a0, 0x18, r9
    BIS     r8, r9, r8
    HW_MTPR r8, PT_MCES
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x12 << 6)
    HW_MFPR v0, PT_PCBB                  ; 0x12 MFPR_PCBB
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x13 << 6)
    HW_MFPR v0, PT_SYSVAL                ; 0x13 MFPR_PRBR
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x14 << 6)
    HW_MTPR a0, PT_SYSVAL                ; 0x14 MTPR_PRBR
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x15 << 6)
    HW_MFPR v0, PT_VMS_PTBR              ; 0x15 MFPR_PTBR (PFN)
    SRL     v0, 13, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x16 << 6)
    HW_MFPR v0, PT_SCBB                  ; 0x16 MFPR_SCBB (PFN)
    SRL     v0, 13, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x17 << 6)
    SLL     a0, 13, r8                   ; 0x17 MTPR_SCBB (PFN -> byte PA)
    HW_MTPR r8, PT_SCBB
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x18 << 6)
    AND     a0, 0xF, r8                  ; 0x18 MTPR_SIRR (level 1..15 -> EV5_SIRR<18:4>)
    BEQ     r8, 1f
    MOV     1, r9
    SLL     r9, r8, r9
    SLL     r9, 3, r9
    HW_MFPR r10, EV5_SIRR
    BIS     r10, r9, r10
    HW_MTPR r10, EV5_SIRR
1:  HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x19 << 6)
    HW_MFPR v0, EV5_SIRR                 ; 0x19 MFPR_SISR (SISR<15:1>)
    SRL     v0, 3, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x1A << 6)
    MOV     1, v0                        ; 0x1A MFPR_TBCHK
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x1B << 6)
    HW_MTPR r31, EV5_ITB_IA              ; 0x1B MTPR_TBIA
    HW_MTPR r31, EV5_DTB_IA
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x1C << 6)
    HW_MTPR r31, EV5_ITB_IAP             ; 0x1C MTPR_TBIAP
    HW_MTPR r31, EV5_DTB_IAP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x1D << 6)
    HW_MTPR a0, EV5_ITB_IS               ; 0x1D MTPR_TBIS
    HW_MTPR a0, EV5_DTB_IS
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x1E << 6)
    HW_MFPR v0, PT_ESP                   ; 0x1E MFPR_ESP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x1F << 6)
    HW_MTPR a0, PT_ESP                   ; 0x1F MTPR_ESP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x20 << 6)
    HW_MFPR v0, PT_SSP                   ; 0x20 MFPR_SSP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x21 << 6)
    HW_MTPR a0, PT_SSP                   ; 0x21 MTPR_SSP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x22 << 6)
    HW_MFPR v0, PT_USP                   ; 0x22 MFPR_USP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x23 << 6)
    HW_MTPR a0, PT_USP                   ; 0x23 MTPR_USP
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x24 << 6)
    HW_MTPR a0, EV5_DTB_IS               ; 0x24 MTPR_TBISD
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x25 << 6)
    HW_MTPR a0, EV5_ITB_IS               ; 0x25 MTPR_TBISI
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x26 << 6)
    HW_MFPR v0, EV5_ASTEN                ; 0x26 MFPR_ASTEN
    AND     v0, 0xF, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x27 << 6)
    HW_MFPR v0, EV5_ASTRR                ; 0x27 MFPR_ASTSR
    AND     v0, 0xF, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x29 << 6)
    HW_MFPR v0, EV5_IVPTBR               ; 0x29 MFPR_VTBR (EV5_IVPTBR is RW; EV5_MVPTBR is WO)
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x2A << 6)
    HW_MTPR a0, EV5_IVPTBR               ; 0x2A MTPR_VTBR
    HW_MTPR a0, EV5_MVPTBR
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x2B << 6)
    HW_MTPR a0, EV5_PMCTR                ; 0x2B MTPR_PERFMON
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x2E << 6)
    BR      r31, vms_mtpr_datfx_handler  ; 0x2E MTPR_DATFX

    .org PAL_VMS_BASE + PALO_CALLPR + (0x30 << 6)
    HW_MFPR v0, PT_VIRBND                ; 0x30 MFPR_VIRBND
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x31 << 6)
    HW_MTPR a0, PT_VIRBND                ; 0x31 MTPR_VIRBND
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x32 << 6)
    HW_MFPR v0, PT_SYSPTBR               ; 0x32 MFPR_SYSPTBR
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x33 << 6)
    HW_MTPR a0, PT_SYSPTBR               ; 0x33 MTPR_SYSPTBR
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x3E << 6)
    MOV     0, v0                        ; 0x3E WTINT
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLPR + (0x3F << 6)
    HW_MFPR v0, PT_WHAMI                 ; 0x3F MFPR_WHAMI
    HW_REI

; -----------------------------------------------------------------------------
; OpenVMS Unprivileged CALL_PAL Table (0x3000..0x3FC0)
; Source: [AARM3] Part II-A Ch. 2 & Ch. 5
; -----------------------------------------------------------------------------
    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x00 << 6)
    LDA     r8, SCB_BPT(r31)             ; 0x80 BPT
    BR      r31, vms_post_scb_same_ipl

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x01 << 6)
    LDA     r8, SCB_BUG(r31)             ; 0x81 BUGCHK
    BR      r31, vms_post_scb_same_ipl

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x02 << 6)
    LDA     r8, SCB_CHME(r31)            ; 0x82 CHME
    MOV     1, r10
    BR      r31, vms_chm_dispatch

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x03 << 6)
    LDA     r8, SCB_CHMK(r31)            ; 0x83 CHMK
    MOV     0, r10
    BR      r31, vms_chm_dispatch

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x04 << 6)
    LDA     r8, SCB_CHMS(r31)            ; 0x84 CHMS
    MOV     2, r10
    BR      r31, vms_chm_dispatch

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x05 << 6)
    LDA     r8, SCB_CHMU(r31)            ; 0x85 CHMU
    MOV     3, r10
    BR      r31, vms_chm_dispatch

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x06 << 6)
    MB                                   ; 0x86 IMB
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x07 << 6)
    BR      r31, vms_insqhil_handler     ; 0x87 INSQHIL

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x08 << 6)
    BR      r31, vms_insqtil_handler     ; 0x88 INSQTIL

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x09 << 6)
    BR      r31, vms_insqhiq_handler     ; 0x89 INSQHIQ

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x0A << 6)
    BR      r31, vms_insqtiq_handler     ; 0x8A INSQTIQ

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x0B << 6)
    BR      r31, vms_insquel_handler     ; 0x8B INSQUEL

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x0C << 6)
    BR      r31, vms_insqueq_handler     ; 0x8C INSQUEQ

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x0D << 6)
    BR      r31, vms_insqueld_handler    ; 0x8D INSQUELD

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x0E << 6)
    BR      r31, vms_insqueqd_handler    ; 0x8E INSQUEQD

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x0F << 6)
    MOV     0, r8                        ; 0x8F PROBER (read check)
    BR      r31, vms_probe_handler

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x10 << 6)
    MOV     1, r8                        ; 0x90 PROBEW (write check)
    BR      r31, vms_probe_handler

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x11 << 6)
    HW_MFPR v0, PT_PS                    ; 0x91 RD_PS -> PS<12:0> (IPL<12:8>, VMM<7>, CM<4:3>, SW<2:0>)
    LI      r8, 0x1FFF
    AND     v0, r8, v0
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x12 << 6)
    BR      r31, vms_rei_handler         ; 0x92 REI

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x13 << 6)
    BR      r31, vms_remqhil_handler     ; 0x93 REMQHIL

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x14 << 6)
    BR      r31, vms_remqtil_handler     ; 0x94 REMQTIL

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x15 << 6)
    BR      r31, vms_remqhiq_handler     ; 0x95 REMQHIQ

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x16 << 6)
    BR      r31, vms_remqtiq_handler     ; 0x96 REMQTIQ

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x17 << 6)
    BR      r31, vms_remquel_handler     ; 0x97 REMQUEL

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x18 << 6)
    BR      r31, vms_remqueq_handler     ; 0x98 REMQUEQ

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x19 << 6)
    BR      r31, vms_remqueld_handler    ; 0x99 REMQUELD

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x1A << 6)
    BR      r31, vms_remqueqd_handler    ; 0x9A REMQUEQD

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x1B << 6)
    BR      r31, vms_swasten_handler     ; 0x9B SWASTEN

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x1C << 6)
    HW_MFPR r8, PT_PS                    ; 0x9C WR_PS_SW
    BIC     r8, 3, r8
    AND     a0, 3, r9
    BIS     r8, r9, r8
    HW_MTPR r8, PT_PS
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x1D << 6)
    BR      r31, vms_rscc_handler        ; 0x9D RSCC (64-bit monotonic system cycle counter)

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x1E << 6)
    HW_MFPR v0, PT_UNIQUE                ; 0x9E RD_UNQ
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x1F << 6)
    HW_MTPR a0, PT_UNIQUE                ; 0x9F WR_UNQ
    HW_REI

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x20 << 6)
    BR      r31, vms_amovrr_handler      ; 0xA0 AMOVRR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x21 << 6)
    BR      r31, vms_amovrm_handler      ; 0xA1 AMOVRM

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x22 << 6)
    BR      r31, vms_insqhil_handler     ; 0xA2 INSQHILR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x23 << 6)
    BR      r31, vms_insqtil_handler     ; 0xA3 INSQTILR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x24 << 6)
    BR      r31, vms_insqhiq_handler     ; 0xA4 INSQHIQR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x25 << 6)
    BR      r31, vms_insqtiq_handler     ; 0xA5 INSQTIQR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x26 << 6)
    BR      r31, vms_remqhil_handler     ; 0xA6 REMQHILR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x27 << 6)
    BR      r31, vms_remqtil_handler     ; 0xA7 REMQTILR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x28 << 6)
    BR      r31, vms_remqhiq_handler     ; 0xA8 REMQHIQR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x29 << 6)
    BR      r31, vms_remqtiq_handler     ; 0xA9 REMQTIQR

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x2A << 6)
    LDA     r8, SCB_GENTRAP(r31)         ; 0xAA GENTRAP
    BR      r31, vms_post_scb_same_ipl

    .org PAL_VMS_BASE + PALO_CALLUNPR + (0x2E << 6)
    HW_MFPR r8, EV5_ICSR                 ; 0xAE CLRFEN
    LI      r9, (1 << ICSR_FPE_V)
    BIC     r8, r9, r8
    HW_MTPR r8, EV5_ICSR
    HW_REI

    .org PAL_VMS_BASE + 0x4000
; -----------------------------------------------------------------------------
; Extended OpenVMS PAL Subroutines (immediately following 16KB table)
; Source: [AARM3] Part II-A Ch. 2-5
; -----------------------------------------------------------------------------
vms_chm_dispatch:
    ; Target mode = min(cur_mode, r10); keep current IPL
    HW_MFPR r9, PT_PS
    SRL     r9, 3, r11
    AND     r11, 3, r11
    CMPULT  r11, r10, r12
    CMOVNE  r12, r11, r10               ; r10 = most privileged of cur_mode, req_mode
    SRL     r9, 8, r9
    AND     r9, 0x1F, r9                ; keep IPL
    BR      r31, vms_post_scb_full

vms_mtpr_ipl_handler:
    HW_MFPR r8, PT_PS
    SRL     r8, 8, v0
    AND     v0, 0x1F, v0                ; Return old IPL in v0
    LI      r9, (0x1F << 8)
    BIC     r8, r9, r8
    AND     a0, 0x1F, r10
    SLL     r10, 8, r9
    BIS     r8, r9, r8
    HW_MTPR r8, PT_PS
    HW_MTPR r10, EV5_IPL
    HW_REI

vms_mtpr_asten_handler:
    ; [AARM3] Part II-A Sec. 2.5.1: new = ((old & a0<3:0>) | a0<7:4>) & 0xF
    HW_MFPR r8, EV5_ASTEN
    AND     r8, 0xF, v0
    AND     a0, 0xF, r9
    AND     r8, r9, r8
    SRL     a0, 4, r9
    AND     r9, 0xF, r9
    BIS     r8, r9, r8
    HW_MTPR r8, EV5_ASTEN
    HW_REI

vms_mtpr_astsr_handler:
    ; [AARM3] Part II-A Sec. 2.5.2: new = ((old & a0<3:0>) | a0<7:4>) & 0xF
    HW_MFPR r8, EV5_ASTRR
    AND     r8, 0xF, v0
    AND     a0, 0xF, r9
    AND     r8, r9, r8
    SRL     a0, 4, r9
    AND     r9, 0xF, r9
    BIS     r8, r9, r8
    HW_MTPR r8, EV5_ASTRR
    HW_REI

vms_mtpr_fen_handler:
    AND     a0, 1, r8
    SLL     r8, ICSR_FPE_V, r9
    HW_MFPR r10, EV5_ICSR
    LI      r11, (1 << ICSR_FPE_V)
    BIC     r10, r11, r10
    BIS     r10, r9, r10
    HW_MTPR r10, EV5_ICSR
    HW_MFPR r9, PT_PCBB
    BEQ     r9, 1f
    HW_LD/VQ r10, VMS_PCB_FEN(r9)
    BIC     r10, 1, r10
    BIS     r10, r8, r10
    HW_ST/VQ r10, VMS_PCB_FEN(r9)
1:  HW_REI

vms_mtpr_datfx_handler:
    AND     a0, 1, r8
    HW_MTPR r8, PT_SCRATCH
    HW_MFPR r9, PT_PCBB
    BEQ     r9, 1f
    HW_LD/VQ r10, VMS_PCB_FEN(r9)
    SLL     r8, 63, r8
    LI      r11, 1
    SLL     r11, 63, r11
    BIC     r10, r11, r10
    BIS     r10, r8, r10
    HW_ST/VQ r10, VMS_PCB_FEN(r9)
1:  HW_REI

vms_swasten_handler:
    ; Swap AST enable bit for current mode: a0<0> = new state, returns old bit in v0
    HW_MFPR r8, PT_PS
    SRL     r8, 3, r9
    AND     r9, 3, r9                   ; current mode (0..3)
    HW_MFPR r10, EV5_ASTEN
    SRL     r10, r9, v0
    AND     v0, 1, v0
    MOV     1, r11
    SLL     r11, r9, r11
    BIC     r10, r11, r10
    AND     a0, 1, r12
    SLL     r12, r9, r12
    BIS     r10, r12, r10
    HW_MTPR r10, EV5_ASTEN
    HW_REI

; OpenVMS SWPCTX (0x05): Save old VMS HWPCB and load new VMS HWPCB at a0
; Source: [AARM3] Part II-A Sec. 4.1
vms_swpctx_handler:
    HW_MFPR r8, PT_PCBB
    BEQ     r8, 1f
    HW_ST/VQ sp, VMS_PCB_KSP(r8)
    HW_MFPR r9, PT_ESP
    HW_ST/VQ r9, VMS_PCB_ESP(r8)
    HW_MFPR r9, PT_SSP
    HW_ST/VQ r9, VMS_PCB_SSP(r8)
    HW_MFPR r9, PT_USP
    HW_ST/VQ r9, VMS_PCB_USP(r8)
    HW_MFPR r9, EV5_ASTEN
    HW_MFPR r10, EV5_ASTRR
    SLL     r10, 4, r10
    BIS     r9, r10, r9
    HW_ST/VQ r9, VMS_PCB_ASTSR_EN(r8)   ; ASTEN<3:0>, ASTSR<7:4> per [AARM3] Sec. 4.1
    HW_MFPR r9, PT_UNIQUE
    HW_ST/VQ r9, VMS_PCB_UNQ(r8)
    RPCC    r9
    HW_ST/VQ r9, VMS_PCB_CC(r8)
1:
    HW_MTPR a0, PT_PCBB
    HW_LD/VQ sp, VMS_PCB_KSP(a0)
    HW_MTPR sp, PT_KSP
    HW_LD/VQ r9, VMS_PCB_ESP(a0)
    HW_MTPR r9, PT_ESP
    HW_LD/VQ r9, VMS_PCB_SSP(a0)
    HW_MTPR r9, PT_SSP
    HW_LD/VQ r9, VMS_PCB_USP(a0)
    HW_MTPR r9, PT_USP
    HW_LD/VQ r9, VMS_PCB_PTBR(a0)
    SLL     r9, 13, r9
    HW_MFPR r10, PT_VMS_PTBR
    CMPEQ   r9, r10, r11
    BNE     r11, 2f
    HW_MTPR r31, EV5_ITB_IAP
    HW_MTPR r31, EV5_DTB_IAP
2:  HW_MTPR r9, PT_VMS_PTBR
    HW_LD/VQ r9, VMS_PCB_ASN(a0)
    AND     r9, 0x7F, r9
    SLL     r9, 4, r10
    HW_MTPR r10, EV5_ITB_ASN
    SLL     r9, 57, r10
    HW_MTPR r10, EV5_DTB_ASN
    HW_LD/VQ r9, VMS_PCB_ASTSR_EN(a0)   ; ASTEN<3:0>, ASTSR<7:4>
    AND     r9, 0xF, r10
    HW_MTPR r10, EV5_ASTEN
    SRL     r9, 4, r10
    AND     r10, 0xF, r10
    HW_MTPR r10, EV5_ASTRR
    HW_LD/VQ r9, VMS_PCB_FEN(a0)
    SRL     r9, 63, r10
    HW_MTPR r10, PT_SCRATCH             ; Restore DATFX<63> -> PT_SCRATCH<0>
    AND     r9, 1, r10
    SLL     r10, ICSR_FPE_V, r10
    HW_MFPR r11, EV5_ICSR
    LI      r12, (1 << ICSR_FPE_V)
    BIC     r11, r12, r11
    BIS     r11, r10, r11
    HW_MTPR r11, EV5_ICSR
    HW_LD/VQ r9, VMS_PCB_UNQ(a0)
    HW_MTPR r9, PT_UNIQUE
    HW_REI

; PROBER / PROBEW ([AARM3] Part II-A Sec. 3.4):
; a0 = base VA, a1 = offset, a2 = access mode (max of caller mode & a2<1:0>)
; r8 = 0 for PROBER, 1 for PROBEW -> returns 1 if accessible, 0 otherwise
vms_probe_handler:
    HW_MFPR r9, PT_PS
    SRL     r9, 3, r9
    AND     r9, 3, r9                   ; caller mode
    AND     a2, 3, r10
    CMPULT  r9, r10, r11
    CMOVNE  r11, r10, r9                ; eff_mode = max_unpriv(caller, a2)
    ; Check base VA and end VA = a0 + a1 (signed 64-bit)
    ADDQ    a0, a1, r10                 ; end VA (r10)
    ; Walk L1/L2/L3 for base (r12=a0) then end (r12=r10) via subroutine
    MOV     a0, r12
    BSR     r14, vms_probe_single_va
    BEQ     v0, 9f
    MOV     r10, r12
    BSR     r14, vms_probe_single_va
    HW_REI
9:  MOV     0, v0
    HW_REI

vms_probe_single_va:
    ; Input: r12 = VA, r9 = mode (0..3), r8 = write(1)/read(0). Output: v0 = 1/0
    SRL     r12, 41, r13
    AND     r13, 3, r13
    CMPEQ   r13, 2, r13                 ; KSEG?
    BEQ     r13, 1f
    BEQ     r9, 7f                      ; KSEG accessible in Kernel mode only
    MOV     0, v0
    RET     (r14)
1:  SLL     r12, 21, r13
    SRA     r13, 21, r13
    CMPEQ   r13, r12, r13               ; Canonical 43-bit sign-extension?
    BEQ     r13, 8f
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, 8f
    SLL     r12, 21, r13
    SRL     r13, 54, r13
    S8ADDQ  r13, r11, r11
    HW_LD/VQ r11, 0(r11)
    BLBC    r11, 4f
    SRL     r11, 32, r11
    SLL     r11, 13, r11
    SLL     r12, 31, r13
    SRL     r13, 54, r13
    S8ADDQ  r13, r11, r11
    HW_LD/VQ r11, 0(r11)
    BLBC    r11, 5f
    SRL     r11, 32, r11
    SLL     r11, 13, r11
    SLL     r12, 41, r13
    SRL     r13, 54, r13
    S8ADDQ  r13, r11, r11
    HW_LD/VQ r11, 0(r11)                ; r11 = L3 PTE
    ; [AARM3] Part II-A Sec. 3.4: PROBER/PROBEW checks ONLY mode protection bits
    ; on the L3 PTE (NOT PTE<V>, so demand-zero / paged-out pages pass probe).
    ADDQ    r9, 8, r13                  ; Read enable bit = 8 + mode
    BNE     r8, 2f
    BR      r31, 3f
2:  ADDQ    r9, 12, r13                 ; Write enable bit = 12 + mode
3:  SRL     r11, r13, r11
    AND     r11, 1, v0
    RET     (r14)
4:  ; L1 PTE invalid: if KRE=0 -> return 0; if KRE=1 -> TNV on L2 PTE VA
    SRL     r11, 8, r13
    AND     r13, 1, r13
    BEQ     r13, 8f
    ; Compute L3 PTE VA then L2 PTE VA = IVPTBR | (((L3_PTE_VA << 21) >> 34) << 3)
    HW_MFPR r11, EV5_IVPTBR
    SLL     r12, 21, r13
    SRL     r13, 34, r13
    SLL     r13, 3, r13
    BIS     r11, r13, r9
    SLL     r9, 21, r13
    SRL     r13, 34, r13
    SLL     r13, 3, r13
    BIS     r11, r13, r9
    BR      r31, 6f
5:  ; L2 PTE invalid: if KRE=0 -> return 0; if KRE=1 -> TNV on L3 PTE VA
    SRL     r11, 8, r13
    AND     r13, 1, r13
    BEQ     r13, 8f
    HW_MFPR r11, EV5_IVPTBR
    SLL     r12, 21, r13
    SRL     r13, 34, r13
    SLL     r13, 3, r13
    BIS     r11, r13, r9
6:  HW_MFPR r13, EV5_EXC_ADDR
    SUBQ    r13, 4, r13
    HW_MTPR r13, EV5_EXC_ADDR
    MOV     0, r10
    LDA     r8, SCB_TNV(r31)
    BR      r31, vms_post_scb_fault_same_ipl
7:  MOV     1, v0
    RET     (r14)
8:  MOV     0, v0
    RET     (r14)

; Translate VA (r12) for read (r13=0) or write (r13=1) using current mode -> PA in r11.
; Preserves r8, r9, r10, r12, r13, r14; clobbers r11, r25.
; On MM fault: backs up EV5_EXC_ADDR by -4 (to CALL_PAL PC) and posts SCB_{TNV,ACV,FOR,FOW}.
vms_pal_va_to_pa:
    SRL     r12, 41, r25
    AND     r25, 3, r25
    CMPEQ   r25, 2, r25                 ; KSEG?
    BEQ     r25, 1f
    HW_MFPR r25, PT_PS
    SRL     r25, 3, r25
    AND     r25, 3, r25
    BNE     r25, vms_pal_fault_acv      ; KSEG requires Kernel mode (0)
    ZAPNOT  r12, 0x1F, r11
    RET     (r14)
1:  SLL     r12, 21, r25
    SRA     r25, 21, r25
    CMPEQ   r25, r12, r25               ; Canonical 43-bit sign-extension?
    BEQ     r25, vms_pal_fault_acv
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, vms_pal_fault_acv
    SLL     r12, 21, r25
    SRL     r25, 54, r25
    S8ADDQ  r25, r11, r11
    HW_LD/VQ r11, 0(r11)                ; L1 PTE
    BLBC    r11, 5f
    SRL     r11, 32, r11
    SLL     r11, 13, r11
    SLL     r12, 31, r25
    SRL     r25, 54, r25
    S8ADDQ  r25, r11, r11
    HW_LD/VQ r11, 0(r11)                ; L2 PTE
    BLBC    r11, 5f
    SRL     r11, 32, r11
    SLL     r11, 13, r11
    SLL     r12, 41, r25
    SRL     r25, 54, r25
    S8ADDQ  r25, r11, r11
    HW_LD/VQ r11, 0(r11)                ; L3 PTE
    HW_MFPR r25, PT_PS
    SRL     r25, 3, r25
    AND     r25, 3, r25
    ADDQ    r25, 8, r25                 ; Read enable bit = 8 + mode
    BEQ     r13, 2f
    ADDQ    r25, 4, r25                 ; Write enable bit = 12 + mode
2:  SRL     r11, r25, r25
    BLBC    r25, vms_pal_fault_acv
    BLBC    r11, vms_pal_fault_tnv
    BR      r31, 6f
5:  SRL     r11, 8, r25
    BLBC    r25, vms_pal_fault_acv
    BR      r31, vms_pal_fault_tnv
6:  BNE     r13, 3f
    AND     r11, 2, r25                 ; PTE<FOR>
    BNE     r25, vms_pal_fault_for
    BR      r31, 4f
3:  AND     r11, 4, r25                 ; PTE<FOW>
    BNE     r25, vms_pal_fault_fow
4:  SRL     r11, 32, r11
    SLL     r11, 13, r11
    LDA     r25, 0x1FFF(r31)
    AND     r12, r25, r25
    BIS     r11, r25, r11
    RET     (r14)

vms_pal_fault_acv:
    LDA     r8, SCB_ACV(r31)
    BR      r31, vms_pal_fault_common
vms_pal_fault_tnv:
    LDA     r8, SCB_TNV(r31)
    BR      r31, vms_pal_fault_common
vms_pal_fault_for:
    LDA     r8, SCB_FOR(r31)
    BR      r31, vms_pal_fault_common
vms_pal_fault_fow:
    LDA     r8, SCB_FOW(r31)
vms_pal_fault_common:
    HW_MFPR r11, EV5_EXC_ADDR
    BIC     r11, 3, r11
    SUBQ    r11, 4, r11                 ; Back up to faulting CALL_PAL PC
    HW_MTPR r11, EV5_EXC_ADDR
    MOV     r12, r9                     ; r4_arg = faulting VA
    MOV     r13, r10                    ; r5_arg = 0 (read) / 1 (write)
    BR      r31, vms_post_scb_fault_same_ipl

; Unaligned-safe Virtual Memory Helpers for Non-Interlocked Queues
; ([AARM3] Part II-A Sec. 2.5: INSQUE{L,Q}{,/D} and REMQUE{L,Q}{,/D} permit
; arbitrary byte alignment, including 8KB page crossings. HW_LD/V and HW_ST/V
; mask PA<1:0> and HW_LD/VQ and HW_ST/VQ mask PA<2:0>, so unaligned accesses
; must load/store via aligned quadwords + Alpha byte-manipulation ops.)
; All helpers preserve r8, r9, r10 and use PT_ENT_MM / PT_ENT_INT / PT_ENT_ARITH.
vms_pal_probe_w4:
    HW_MTPR r14, PT_ENT_MM
    HW_MTPR r12, PT_ENT_INT
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; probe VA+0 for write
    AND     r12, 3, r25
    BEQ     r25, 1f
    ADDQ    r12, 3, r12
    BSR     r14, vms_pal_va_to_pa       ; probe VA+3 for write (page crossing)
1:  HW_MFPR r12, PT_ENT_INT
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)

vms_pal_probe_w8:
    HW_MTPR r14, PT_ENT_MM
    HW_MTPR r12, PT_ENT_INT
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; probe VA+0 for write
    AND     r12, 7, r25
    BEQ     r25, 1f
    ADDQ    r12, 7, r12
    BSR     r14, vms_pal_va_to_pa       ; probe VA+7 for write (page crossing)
1:  HW_MFPR r12, PT_ENT_INT
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)

vms_pal_ld_lu:
    HW_MTPR r14, PT_ENT_MM
    HW_MTPR r12, PT_ENT_INT
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+0)
    AND     r12, 3, r25
    BNE     r25, 1f
    HW_LD/V r11, 0(r11)                 ; aligned fast path (sext32)
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)
1:  HW_LD/VQ r25, 0(r11)                ; aligned quadword q0
    EXTLL   r25, r12, r11               ; low bytes of longword
    AND     r12, 7, r25
    CMPLT   r25, 5, r25                 ; offset 1..4 fits inside q0
    BNE     r25, 2f
    HW_MTPR r11, PT_ENT_ARITH
    ADDQ    r12, 3, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+3)
    HW_LD/VQ r25, 0(r11)                ; aligned quadword q1
    HW_MFPR r12, PT_ENT_INT
    EXTLH   r25, r12, r25               ; high bytes of longword
    HW_MFPR r11, PT_ENT_ARITH
    BIS     r11, r25, r11
2:  ADDL    r11, 0, r11                 ; sign-extend 32 -> 64
    HW_MFPR r12, PT_ENT_INT
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)

vms_pal_st_lu:
    HW_MTPR r14, PT_ENT_MM
    HW_MTPR r12, PT_ENT_INT
    HW_MTPR r25, PT_ENT_ARITH
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+0)
    AND     r12, 3, r25
    BNE     r25, 1f
    HW_MFPR r25, PT_ENT_ARITH
    HW_ST/V r25, 0(r11)                 ; aligned fast path
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)
1:  HW_LD/VQ r12, 0(r11)                ; q0
    HW_MFPR r13, PT_ENT_INT
    MSKLL   r12, r13, r12
    HW_MFPR r25, PT_ENT_ARITH
    INSLL   r25, r13, r25
    BIS     r12, r25, r12
    HW_ST/VQ r12, 0(r11)
    AND     r13, 7, r25
    CMPLT   r25, 5, r25                 ; fits inside q0?
    BNE     r25, 2f
    ADDQ    r13, 3, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+3)
    HW_LD/VQ r12, 0(r11)                ; q1
    HW_MFPR r13, PT_ENT_INT
    MSKLH   r12, r13, r12
    HW_MFPR r25, PT_ENT_ARITH
    INSLH   r25, r13, r25
    BIS     r12, r25, r12
    HW_ST/VQ r12, 0(r11)
2:  HW_MFPR r12, PT_ENT_INT
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)

vms_pal_ld_qu:
    HW_MTPR r14, PT_ENT_MM
    HW_MTPR r12, PT_ENT_INT
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+0)
    AND     r12, 7, r25
    BNE     r25, 1f
    HW_LD/VQ r11, 0(r11)                ; aligned fast path
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)
1:  HW_LD/VQ r25, 0(r11)                ; q0
    EXTQL   r25, r12, r11               ; low bytes
    HW_MTPR r11, PT_ENT_ARITH
    ADDQ    r12, 7, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+7)
    HW_LD/VQ r25, 0(r11)                ; q1
    HW_MFPR r12, PT_ENT_INT
    EXTQH   r25, r12, r25               ; high bytes
    HW_MFPR r11, PT_ENT_ARITH
    BIS     r11, r25, r11
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)

vms_pal_st_qu:
    HW_MTPR r14, PT_ENT_MM
    HW_MTPR r12, PT_ENT_INT
    HW_MTPR r25, PT_ENT_ARITH
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+0)
    AND     r12, 7, r25
    BNE     r25, 1f
    HW_MFPR r25, PT_ENT_ARITH
    HW_ST/VQ r25, 0(r11)                ; aligned fast path
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)
1:  HW_LD/VQ r12, 0(r11)                ; q0
    HW_MFPR r13, PT_ENT_INT
    MSKQL   r12, r13, r12
    HW_MFPR r25, PT_ENT_ARITH
    INSQL   r25, r13, r25
    BIS     r12, r25, r12
    HW_ST/VQ r12, 0(r11)
    ADDQ    r13, 7, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(VA+7)
    HW_LD/VQ r12, 0(r11)                ; q1
    HW_MFPR r13, PT_ENT_INT
    MSKQH   r12, r13, r12
    HW_MFPR r25, PT_ENT_ARITH
    INSQH   r25, r13, r25
    BIS     r12, r25, r12
    HW_ST/VQ r12, 0(r11)
    HW_MFPR r12, PT_ENT_INT
    HW_MFPR r14, PT_ENT_MM
    RET     (r14)

; Non-interlocked Doubly-Linked Queue Ops ([AARM3] Part II-A Sec. 2.5):
;   INSQUEL/D (a0=pred, a1=entry): v0 = 1 if queue was empty, else 0
;   INSQUEQ/D (a0=pred, a1=entry): v0 = 1 if queue was empty, else 0
;   REMQUEL/D (a0=entry): r1 = entry, v0 = -1 if already empty, 0 if now empty, +1 else
;   REMQUEQ/D (a0=entry): r1 = entry, v0 = -1 if already empty, 0 if now empty, +1 else
vms_insqueld_handler:
    ADDL    a0, 0, r12
    BSR     r14, vms_pal_ld_lu
    MOV     r11, r8                     ; deref predecessor pointer
    BR      r31, vms_insquel_body
vms_insquel_handler:
    ADDL    a0, 0, r8
vms_insquel_body:
    ADDL    a1, 0, r9
    MOV     r8, r12
    BSR     r14, vms_pal_ld_lu
    MOV     r11, r10                    ; next = pred->flink (32-bit sext)
    ; Validate all 4 write targets before modifying memory
    MOV     r8, r12
    BSR     r14, vms_pal_probe_w4       ; pred+0
    MOV     r9, r12
    BSR     r14, vms_pal_probe_w4       ; entry+0
    ADDQ    r9, 4, r12
    BSR     r14, vms_pal_probe_w4       ; entry+4
    ADDQ    r10, 4, r12
    BSR     r14, vms_pal_probe_w4       ; next+4
    ; Commit queue pointer updates
    ADDQ    r10, 4, r12
    MOV     r9, r25
    BSR     r14, vms_pal_st_lu          ; next->blink = entry
    MOV     r9, r12
    MOV     r10, r25
    BSR     r14, vms_pal_st_lu          ; entry->flink = next
    ADDQ    r9, 4, r12
    MOV     r8, r25
    BSR     r14, vms_pal_st_lu          ; entry->blink = pred
    MOV     r8, r12
    MOV     r9, r25
    BSR     r14, vms_pal_st_lu          ; pred->flink = entry
    CMPEQ   r10, r8, v0                 ; v0 = 1 if queue was empty
    HW_REI

vms_insqueqd_handler:
    MOV     a0, r12
    BSR     r14, vms_pal_ld_qu
    MOV     r11, r8                     ; deref predecessor pointer
    BR      r31, vms_insqueq_body
vms_insqueq_handler:
    MOV     a0, r8
vms_insqueq_body:
    MOV     a1, r9
    MOV     r8, r12
    BSR     r14, vms_pal_ld_qu
    MOV     r11, r10                    ; next = pred->flink (64-bit)
    ; Validate all 4 write targets before modifying memory
    MOV     r8, r12
    BSR     r14, vms_pal_probe_w8       ; pred+0
    MOV     r9, r12
    BSR     r14, vms_pal_probe_w8       ; entry+0
    ADDQ    r9, 8, r12
    BSR     r14, vms_pal_probe_w8       ; entry+8
    ADDQ    r10, 8, r12
    BSR     r14, vms_pal_probe_w8       ; next+8
    ; Commit queue pointer updates
    ADDQ    r10, 8, r12
    MOV     r9, r25
    BSR     r14, vms_pal_st_qu          ; next->blink = entry
    MOV     r9, r12
    MOV     r10, r25
    BSR     r14, vms_pal_st_qu          ; entry->flink = next
    ADDQ    r9, 8, r12
    MOV     r8, r25
    BSR     r14, vms_pal_st_qu          ; entry->blink = pred
    MOV     r8, r12
    MOV     r9, r25
    BSR     r14, vms_pal_st_qu          ; pred->flink = entry
    CMPEQ   r10, r8, v0                 ; v0 = 1 if queue was empty
    HW_REI

vms_remqueld_handler:
    ADDL    a0, 0, r12
    BSR     r14, vms_pal_ld_lu
    MOV     r11, r8
    BR      r31, vms_remquel_body
vms_remquel_handler:
    ADDL    a0, 0, r8
vms_remquel_body:
    MOV     r8, r12
    BSR     r14, vms_pal_ld_lu
    MOV     r11, r9                     ; s = entry->flink
    ADDQ    r8, 4, r12
    BSR     r14, vms_pal_ld_lu
    MOV     r11, r10                    ; p = entry->blink
    CMPEQ   r8, r10, r11                ; already empty (e == p)?
    BNE     r11, 1f
    MOV     r10, r12
    BSR     r14, vms_pal_probe_w4       ; p+0
    ADDQ    r9, 4, r12
    BSR     r14, vms_pal_probe_w4       ; s+4
    ADDQ    r9, 4, r12
    MOV     r10, r25
    BSR     r14, vms_pal_st_lu          ; s->blink = p
    MOV     r10, r12
    MOV     r9, r25
    BSR     r14, vms_pal_st_lu          ; p->flink = s
    CMPEQ   r9, r10, r11                ; now empty (s == p)?
    XOR     r11, 1, v0                  ; v0 = 0 if now empty, 1 if entries remain
    MOV     r8, r1
    HW_REI
1:  LI      v0, -1
    MOV     r8, r1
    HW_REI

vms_remqueqd_handler:
    MOV     a0, r12
    BSR     r14, vms_pal_ld_qu
    MOV     r11, r8
    BR      r31, vms_remqueq_body
vms_remqueq_handler:
    MOV     a0, r8
vms_remqueq_body:
    MOV     r8, r12
    BSR     r14, vms_pal_ld_qu
    MOV     r11, r9                     ; s = entry->flink
    ADDQ    r8, 8, r12
    BSR     r14, vms_pal_ld_qu
    MOV     r11, r10                    ; p = entry->blink
    CMPEQ   r8, r10, r11
    BNE     r11, 1f
    MOV     r10, r12
    BSR     r14, vms_pal_probe_w8       ; p+0
    ADDQ    r9, 8, r12
    BSR     r14, vms_pal_probe_w8       ; s+8
    ADDQ    r9, 8, r12
    MOV     r10, r25
    BSR     r14, vms_pal_st_qu          ; s->blink = p
    MOV     r10, r12
    MOV     r9, r25
    BSR     r14, vms_pal_st_qu          ; p->flink = s
    CMPEQ   r9, r10, r11
    XOR     r11, 1, v0                  ; v0 = 0 if now empty, 1 if entries remain
    MOV     r8, r1
    HW_REI
1:  LI      v0, -1
    MOV     r8, r1
    HW_REI

; -----------------------------------------------------------------------------
; Interlocked Self-Relative Queue Operations ([AARM3] Part II-A Sec. 2.2)
;   INSQHIL/INSQTIL (32-bit disp): a0 = header, a1 = entry -> v0 (1 empty, 0 not, -1 busy)
;   INSQHIQ/INSQTIQ (64-bit disp): a0 = header, a1 = entry -> v0 (1 empty, 0 not, -1 busy)
;   REMQHIL/REMQTIL/REMQHIQ/REMQTIQ: a0 = header -> r1 = entry, v0 (0 empty, 2 now empty, 1 not, -1 busy)
; -----------------------------------------------------------------------------
vms_insqhil_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 1f
    ADDQ    a0, r8, r9                  ; old_head = header + disp
    MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(entry+0)
    ADDQ    a1, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+4)
    ADDQ    r9, 4, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(old_head+4)
    SUBQ    a1, r9, r10
    HW_ST/V r10, 0(r11)                 ; old_head->blink = entry - old_head
    SUBQ    r9, a1, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/V r10, 0(r11)                 ; entry->flink = old_head - entry
    SUBQ    a0, a1, r10
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/V r10, 0(r11)                 ; entry->blink = header - entry
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r10, 0(r11)                 ; header->head = entry - header
    MOV     0, v0
    HW_REI
1:  MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    a0, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(header+4)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+0)
    ADDQ    a1, 4, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(entry+4)
    SUBQ    a0, a1, r10
    HW_ST/V r10, 0(r11)
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/V r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/V r10, 0(r11)
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r10, 0(r11)
    MOV     1, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_insqtil_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 1f
    ADDQ    a0, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r9, 0(r11)
    ADDQ    a0, r9, r9                  ; old_tail = header + tail_disp
    ADDQ    a0, 4, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+4)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(entry+0)
    ADDQ    a1, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+4)
    MOV     r9, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(old_tail+0)
    SUBQ    a1, r9, r10
    HW_ST/V r10, 0(r11)
    SUBQ    a0, a1, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/V r10, 0(r11)
    SUBQ    r9, a1, r10
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/V r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r10, 0(r11)
    MOV     0, v0
    HW_REI
1:  MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    a0, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(header+4)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+0)
    ADDQ    a1, 4, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(entry+4)
    SUBQ    a0, a1, r10
    HW_ST/V r10, 0(r11)
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/V r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/V r10, 0(r11)
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r10, 0(r11)
    MOV     1, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_insqhiq_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 1f
    ADDQ    a0, r8, r9
    MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(entry+0)
    ADDQ    a1, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+8)
    ADDQ    r9, 8, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(old_head+8)
    SUBQ    a1, r9, r10
    HW_ST/VQ r10, 0(r11)
    SUBQ    r9, a1, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/VQ r10, 0(r11)
    SUBQ    a0, a1, r10
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/VQ r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r10, 0(r11)
    MOV     0, v0
    HW_REI
1:  MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    a0, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(header+8)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+0)
    ADDQ    a1, 8, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(entry+8)
    SUBQ    a0, a1, r10
    HW_ST/VQ r10, 0(r11)
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/VQ r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/VQ r10, 0(r11)
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r10, 0(r11)
    MOV     1, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_insqtiq_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 1f
    ADDQ    a0, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r9, 0(r11)
    ADDQ    a0, r9, r9
    ADDQ    a0, 8, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+8)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(entry+0)
    ADDQ    a1, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+8)
    MOV     r9, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(old_tail+0)
    SUBQ    a1, r9, r10
    HW_ST/VQ r10, 0(r11)
    SUBQ    a0, a1, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/VQ r10, 0(r11)
    SUBQ    r9, a1, r10
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/VQ r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r10, 0(r11)
    MOV     0, v0
    HW_REI
1:  MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    a0, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_IF              ; PA(header+8)
    MOV     a1, r12
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_SYS             ; PA(entry+0)
    ADDQ    a1, 8, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(entry+8)
    SUBQ    a0, a1, r10
    HW_ST/VQ r10, 0(r11)
    HW_MFPR r11, PT_ENT_SYS
    HW_ST/VQ r10, 0(r11)
    SUBQ    a1, a0, r10
    HW_MFPR r11, PT_ENT_IF
    HW_ST/VQ r10, 0(r11)
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r10, 0(r11)
    MOV     1, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_remqhil_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 8f
    ADDQ    a0, r8, r9                  ; r9 = removed entry a
    MOV     r9, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r10, 0(r11)
    ADDQ    r9, r10, r10                ; r10 = next entry b
    CMPEQ   r10, a0, r11
    BNE     r11, 2f
    MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    r10, 4, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(next+4)
    SUBQ    a0, r10, r12
    HW_ST/V r12, 0(r11)
    SUBQ    r10, a0, r12
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r12, 0(r11)
    MOV     r9, r1
    MOV     1, v0
    HW_REI
2:  MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    a0, 4, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(header+4)
    HW_ST/V r31, 0(r11)
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r31, 0(r11)
    MOV     r9, r1
    MOV     2, v0
    HW_REI
8:  MOV     0, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_remqtil_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 8f
    ADDQ    a0, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r9, 0(r11)
    CMPEQ   r8, r9, r10
    BNE     r10, vms_remqhil_handler
    ADDQ    a0, r9, r9                  ; r9 = removed tail c
    ADDQ    r9, 4, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r10, 0(r11)
    ADDQ    r9, r10, r10                ; r10 = prev b
    ADDQ    a0, 4, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+4)
    MOV     r10, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(prev+0)
    SUBQ    a0, r10, r12
    HW_ST/V r12, 0(r11)
    SUBQ    r10, a0, r12
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/V r12, 0(r11)
    MOV     r9, r1
    MOV     1, v0
    HW_REI
8:  MOV     0, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_remqhiq_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 8f
    ADDQ    a0, r8, r9                  ; r9 = removed entry a
    MOV     r9, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r10, 0(r11)
    ADDQ    r9, r10, r10                ; r10 = next b
    CMPEQ   r10, a0, r11
    BNE     r11, 2f
    MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    r10, 8, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(next+8)
    SUBQ    a0, r10, r12
    HW_ST/VQ r12, 0(r11)
    SUBQ    r10, a0, r12
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r12, 0(r11)
    MOV     r9, r1
    MOV     1, v0
    HW_REI
2:  MOV     a0, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+0)
    ADDQ    a0, 8, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(header+8)
    HW_ST/VQ r31, 0(r11)
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r31, 0(r11)
    MOV     r9, r1
    MOV     2, v0
    HW_REI
8:  MOV     0, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

vms_remqtiq_handler:
    MOV     a0, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r8, 0(r11)
    BLBS    r8, 9f
    BEQ     r8, 8f
    ADDQ    a0, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r9, 0(r11)
    CMPEQ   r8, r9, r10
    BNE     r10, vms_remqhiq_handler
    ADDQ    a0, r9, r9
    ADDQ    r9, 8, r12
    BSR     r14, vms_pal_va_to_pa
    HW_LD/VQ r10, 0(r11)
    ADDQ    r9, r10, r10
    ADDQ    a0, 8, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MTPR r11, PT_ENT_UNA             ; PA(header+8)
    MOV     r10, r12
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(prev+0)
    SUBQ    a0, r10, r12
    HW_ST/VQ r12, 0(r11)
    SUBQ    r10, a0, r12
    HW_MFPR r11, PT_ENT_UNA
    HW_ST/VQ r12, 0(r11)
    MOV     r9, r1
    MOV     1, v0
    HW_REI
8:  MOV     0, v0
    HW_REI
9:  LI      v0, -1
    HW_REI

; -----------------------------------------------------------------------------
; Atomic Move Register/Register (AMOVRR 0xA0) & Register/Memory (AMOVRM 0xA1)
; Source: [AARM3] Part II-A Sec. 2.1
; -----------------------------------------------------------------------------
vms_amov_write_sized:
    ; Helper: r8=val, r9=dst_va, r10=len (0=B, 1=W, 2=L, 3=Q), r14=ret
    ; Uses PT_ENT_MM to preserve r14 across vms_pal_va_to_pa.
    HW_MTPR r14, PT_ENT_MM
    MOV     r9, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa       ; r11 = PA(dst_va)
    HW_MFPR r14, PT_ENT_MM
    AND     r10, 3, r10
    BEQ     r10, 1f
    CMPEQ   r10, 1, r25
    BNE     r25, 2f
    CMPEQ   r10, 2, r25
    BNE     r25, 3f
    HW_ST/VQ r8, 0(r11)
    RET     (r14)
1:  BIC     r11, 7, r25                 ; Byte store via aligned RMW quadword
    HW_LD/VQ r12, 0(r25)
    MSKBL   r12, r11, r12
    INSBL   r8, r11, r11
    BIS     r12, r11, r12
    HW_ST/VQ r12, 0(r25)
    RET     (r14)
2:  BIC     r11, 7, r25                 ; Word store via aligned RMW quadword
    HW_LD/VQ r12, 0(r25)
    MSKWL   r12, r11, r12
    INSWL   r8, r11, r11
    BIS     r12, r11, r12
    HW_ST/VQ r12, 0(r25)
    RET     (r14)
3:  HW_ST/V r8, 0(r11)
    RET     (r14)

vms_amovrr_handler:
    MOV     r16, r8
    MOV     r17, r9
    MOV     r18, r10
    BSR     r14, vms_amov_write_sized
    MOV     r19, r8
    MOV     r20, r9
    MOV     r21, r10
    BSR     r14, vms_amov_write_sized
    MOV     1, r18                      ; Success
    HW_REI

vms_amovrm_handler:
    MOV     r16, r8
    MOV     r17, r9
    MOV     r18, r10
    BSR     r14, vms_amov_write_sized
    AND     r21, 0x3F, r10              ; r10 = longword count (preserved by vms_pal_va_to_pa)
    MOV     r19, r8                     ; r8 = src VA
    MOV     r20, r9                     ; r9 = dst VA
1:
    BEQ     r10, 2f
    MOV     r8, r12
    MOV     0, r13
    BSR     r14, vms_pal_va_to_pa
    HW_LD/V r11, 0(r11)
    HW_MTPR r11, PT_ENT_UNA             ; Save loaded longword
    MOV     r9, r12
    MOV     1, r13
    BSR     r14, vms_pal_va_to_pa
    HW_MFPR r12, PT_ENT_UNA
    HW_ST/V r12, 0(r11)
    ADDQ    r8, 4, r8
    ADDQ    r9, 4, r9
    SUBQ    r10, 1, r10
    BR      r31, 1b
2:
    MOV     1, r18
    HW_REI

; -----------------------------------------------------------------------------
; OpenVMS In-Place Unaligned Data Access Fixup ([AARM3] Part II-A Sec. 5.4;
; [EV5HRM] Sec. 5.2.6 EV5_MM_STAT<16:6>: opcode<16:11>, Ra<10:6>, WR<0>)
; Emulates LDWU/STW/LDL/STL/LDQ/STQ, advances EXC_ADDR by +4, and either
; returns via HW_REI (DATFX!=0) or posts SCB_ALIGN (DATFX==0).
; -----------------------------------------------------------------------------
vms_algn_handler:
    HW_MFPR r8, EV5_VA
    HW_MFPR r9, EV5_MM_STAT
    HW_MTPR r8, PT_ENT_UNA              ; Save faulting VA
    HW_MTPR r9, PT_ENT_IF               ; Save MM_STAT
    SRL     r9, 11, r10
    AND     r10, 0x3F, r10              ; r10 = opcode
    CMPEQ   r10, 0x0C, r12              ; LDWU
    BNE     r12, 1f
    CMPEQ   r10, 0x0D, r12              ; STW
    BNE     r12, 1f
    CMPEQ   r10, 0x28, r12              ; LDL
    BNE     r12, 2f
    CMPEQ   r10, 0x2C, r12              ; STL
    BNE     r12, 2f
    CMPEQ   r10, 0x29, r12              ; LDQ
    BNE     r12, 3f
    CMPEQ   r10, 0x2D, r12              ; STQ
    BNE     r12, 3f
    ; Unsupported unaligned opcode -> SCB_RSVI
    LDA     r8, SCB_RSVI(r31)
    BR      r31, vms_post_scb_same_ipl
1:  MOV     2, r11
    BR      r31, 4f
2:  MOV     4, r11
    BR      r31, 4f
3:  MOV     8, r11
4:
    HW_MTPR r11, PT_KGP                 ; Save access size across PT walk
    BIC     r8, 7, r8                   ; va_lo = va & ~7
    BSR     r14, vms_algn_va_to_pa
    HW_MTPR r12, PT_ENT_SYS             ; Save pa_lo
    HW_MFPR r8, PT_ENT_UNA
    HW_MFPR r11, PT_KGP                 ; Restore access size
    ADDQ    r8, r11, r9
    SUBQ    r9, 1, r9
    BIC     r9, 7, r9                   ; va_hi = (va + size - 1) & ~7
    BIC     r8, 7, r8                   ; va_lo
    CMPEQ   r8, r9, r10
    BNE     r10, 5f
    MOV     r9, r8
    BSR     r14, vms_algn_va_to_pa
    MOV     r12, r25                    ; r25 = pa_hi
    BR      r31, 6f
5:  MOV     r12, r25                    ; pa_hi == pa_lo
6:
    HW_MFPR r8, PT_ENT_UNA              ; r8 = va
    HW_MFPR r9, PT_ENT_IF               ; r9 = mm_stat
    HW_MFPR r11, PT_ENT_SYS             ; r11 = pa_lo
    SRL     r9, 11, r10
    AND     r10, 0x3F, r10
    CMPEQ   r10, 0x0C, r12              ; LDWU
    BNE     r12, vms_algn_ldwu
    CMPEQ   r10, 0x28, r12              ; LDL
    BNE     r12, vms_algn_ldl
    CMPEQ   r10, 0x29, r12              ; LDQ
    BNE     r12, vms_algn_ldq
    ; Store (STW=0x0D, STL=0x2C, STQ=0x2D): fetch Ra value into r13
    SRL     r9, 6, r10
    AND     r10, 0x1F, r10
    BSR     r14, vms_algn_get_reg       ; r13 = R[Ra]
    HW_MFPR r8, PT_ENT_UNA
    HW_MFPR r9, PT_ENT_IF
    HW_MFPR r11, PT_ENT_SYS
    SRL     r9, 11, r10
    AND     r10, 0x3F, r10
    CMPEQ   r10, 0x0D, r12              ; STW
    BNE     r12, vms_algn_stw
    CMPEQ   r10, 0x2C, r12              ; STL
    BNE     r12, vms_algn_stl
    ; STQ (0x2D)
    HW_LD/VQ r9, 0(r11)
    MSKQL   r9, r8, r9
    INSQL   r13, r8, r12
    BIS     r9, r12, r9
    HW_ST/VQ r9, 0(r11)
    CMPEQ   r11, r25, r12
    BNE     r12, vms_algn_finish
    HW_LD/VQ r10, 0(r25)
    MSKQH   r10, r8, r10
    INSQH   r13, r8, r12
    BIS     r10, r12, r10
    HW_ST/VQ r10, 0(r25)
    BR      r31, vms_algn_finish

vms_algn_stw:
    HW_LD/VQ r9, 0(r11)
    MSKWL   r9, r8, r9
    INSWL   r13, r8, r12
    BIS     r9, r12, r9
    HW_ST/VQ r9, 0(r11)
    CMPEQ   r11, r25, r12
    BNE     r12, vms_algn_finish
    HW_LD/VQ r10, 0(r25)
    MSKWH   r10, r8, r10
    INSWH   r13, r8, r12
    BIS     r10, r12, r10
    HW_ST/VQ r10, 0(r25)
    BR      r31, vms_algn_finish

vms_algn_stl:
    HW_LD/VQ r9, 0(r11)
    MSKLL   r9, r8, r9
    INSLL   r13, r8, r12
    BIS     r9, r12, r9
    HW_ST/VQ r9, 0(r11)
    CMPEQ   r11, r25, r12
    BNE     r12, vms_algn_finish
    HW_LD/VQ r10, 0(r25)
    MSKLH   r10, r8, r10
    INSLH   r13, r8, r12
    BIS     r10, r12, r10
    HW_ST/VQ r10, 0(r25)
    BR      r31, vms_algn_finish

vms_algn_ldwu:
    HW_LD/VQ r9, 0(r11)
    HW_LD/VQ r10, 0(r25)
    EXTWL   r9, r8, r13
    EXTWH   r10, r8, r12
    BIS     r13, r12, r13
    BR      r31, vms_algn_ld_wb

vms_algn_ldl:
    HW_LD/VQ r9, 0(r11)
    HW_LD/VQ r10, 0(r25)
    EXTLL   r9, r8, r13
    EXTLH   r10, r8, r12
    BIS     r13, r12, r13
    ADDL    r31, r13, r13               ; Sign-extend 32-bit LDL result
    BR      r31, vms_algn_ld_wb

vms_algn_ldq:
    HW_LD/VQ r9, 0(r11)
    HW_LD/VQ r10, 0(r25)
    EXTQL   r9, r8, r13
    EXTQH   r10, r8, r12
    BIS     r13, r12, r13

vms_algn_ld_wb:
    HW_MFPR r10, PT_ENT_IF
    SRL     r10, 6, r10
    AND     r10, 0x1F, r10
    BSR     r14, vms_algn_set_reg

vms_algn_finish:
    HW_MFPR r8, EV5_EXC_ADDR
    BIC     r8, 3, r8
    ADDQ    r8, 4, r8                   ; Advance PC past unaligned instruction
    HW_MTPR r8, EV5_EXC_ADDR
    HW_MFPR r11, PT_SCRATCH             ; Check DATFX (MTPR_DATFX)
    AND     r11, 1, r11
    BNE     r11, vms_algn_rei
    HW_MFPR r9, PT_ENT_UNA              ; r4 = faulting VA
    HW_MFPR r10, PT_ENT_IF
    AND     r10, 1, r10                 ; r5 = 0 (read) / 1 (write)
    LDA     r8, SCB_ALIGN(r31)
    BR      r31, vms_post_scb_fault_same_ipl
vms_algn_rei:
    HW_REI

; Walk 3-level VMS PT for 8-byte aligned VA in r8 -> PA in r12
; Enforces KSEG kernel-only check, 43-bit canonical VA, mode R/W protection, and FOR/FOW.
vms_algn_va_to_pa:
    SRL     r8, 41, r9
    AND     r9, 3, r9
    CMPEQ   r9, 2, r10
    BNE     r10, 1f
    SLL     r8, 21, r9
    SRA     r9, 21, r9
    CMPEQ   r9, r8, r9                  ; Canonical 43-bit sign-extension?
    BEQ     r9, vms_algn_acv
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, vms_algn_acv
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)                ; L1 PTE
    BLBC    r12, 5f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)                ; L2 PTE
    BLBC    r12, 5f
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)                ; L3 PTE
    HW_MFPR r9, PT_PS
    SRL     r9, 3, r9
    AND     r9, 3, r9                   ; current mode (0..3)
    ADDQ    r9, 8, r9                   ; Read enable bit = 8 + mode
    HW_MFPR r10, PT_ENT_IF              ; saved MM_STAT (bit 0 = write)
    BLBC    r10, 2f
    ADDQ    r9, 4, r9                   ; Write enable bit = 12 + mode
2:  SRL     r12, r9, r11
    BLBC    r11, vms_algn_acv           ; Permission denied -> SCB_ACV
    BLBC    r12, vms_algn_tnv           ; PTE<V> == 0 -> SCB_TNV
    BLBS    r10, 3f                     ; Write path: check FOW
    SRL     r12, 1, r11
    BLBS    r11, vms_algn_for           ; PTE<FOR> -> SCB_FOR
    BR      r31, 4f
3:  SRL     r12, 2, r11
    BLBS    r11, vms_algn_fow           ; PTE<FOW> -> SCB_FOW
4:  SRL     r12, 32, r12
    SLL     r12, 13, r12
    LDA     r10, 0x1FFF(r31)
    AND     r8, r10, r10
    BIS     r12, r10, r12
    RET     (r14)
5:  ; Invalid L1/L2 PTE: KRE=0 -> ACV, KRE=1 -> TNV
    SRL     r12, 8, r9
    BLBC    r9, vms_algn_acv
    BR      r31, vms_algn_tnv
1:  HW_MFPR r9, PT_PS
    SRL     r9, 3, r9
    AND     r9, 3, r9
    BNE     r9, vms_algn_acv            ; KSEG requires Kernel mode (0)
    ZAPNOT  r8, 0x1F, r12
    RET     (r14)

vms_algn_acv:
    LDA     r8, SCB_ACV(r31)
    BR      r31, vms_algn_mmf
vms_algn_for:
    LDA     r8, SCB_FOR(r31)
    BR      r31, vms_algn_mmf
vms_algn_fow:
    LDA     r8, SCB_FOW(r31)
    BR      r31, vms_algn_mmf
vms_algn_tnv:
    LDA     r8, SCB_TNV(r31)
vms_algn_mmf:
    HW_MFPR r9, PT_ENT_UNA
    HW_MFPR r10, PT_ENT_IF
    AND     r10, 1, r10
    BR      r31, vms_post_scb_fault_same_ipl

; Read architectural register r10 (0..31) into r13 (preserves r0..r2 via PALtemps)
vms_algn_get_reg:
    HW_MTPR r0, PT_ENT_INT
    HW_MTPR r1, PT_ENT_ARITH
    HW_MTPR r2, PT_ENT_MM
    MOV     r10, r0
    HW_MFPR r2, EV5_ICSR
    LI      r1, (1 << ICSR_SDE_V)
    BIC     r2, r1, r2
    HW_MTPR r2, EV5_ICSR                ; Disable shadow regs to read architectural R8..R14/R25
    LI      r2, vms_algn_rd_tbl
    S8ADDQ  r0, r2, r2
    JMP     r31, (r2)
vms_algn_rd_done:
    HW_MFPR r2, EV5_ICSR
    LI      r0, (1 << ICSR_SDE_V)
    BIS     r2, r0, r2
    HW_MTPR r2, EV5_ICSR                ; Re-enable shadow regs
    MOV     r1, r13
    HW_MFPR r2, PT_ENT_MM
    HW_MFPR r1, PT_ENT_ARITH
    HW_MFPR r0, PT_ENT_INT
    RET     (r14)

; Write r13 into architectural register r10 (0..31)
vms_algn_set_reg:
    HW_MTPR r0, PT_ENT_INT
    HW_MTPR r1, PT_ENT_ARITH
    HW_MTPR r2, PT_ENT_MM
    HW_MTPR r13, PT_KGP
    MOV     r10, r0
    HW_MFPR r2, EV5_ICSR
    LI      r1, (1 << ICSR_SDE_V)
    BIC     r2, r1, r2
    HW_MTPR r2, EV5_ICSR                ; Disable shadow regs
    HW_MFPR r1, PT_KGP
    LI      r2, vms_algn_wr_tbl
    S8ADDQ  r0, r2, r2
    JMP     r31, (r2)
vms_algn_wr_done:
    HW_MFPR r2, EV5_ICSR
    LI      r0, (1 << ICSR_SDE_V)
    BIS     r2, r0, r2
    HW_MTPR r2, EV5_ICSR                ; Re-enable shadow regs
    HW_MFPR r2, PT_ENT_MM
    HW_MFPR r1, PT_ENT_ARITH
    HW_MFPR r0, PT_ENT_INT
    RET     (r14)

    .align 3
vms_algn_rd_tbl:
    HW_MFPR r1, PT_ENT_INT
    BR      r31, vms_algn_rd_done
    HW_MFPR r1, PT_ENT_ARITH
    BR      r31, vms_algn_rd_done
    HW_MFPR r1, PT_ENT_MM
    BR      r31, vms_algn_rd_done
    MOV     r3, r1
    BR      r31, vms_algn_rd_done
    MOV     r4, r1
    BR      r31, vms_algn_rd_done
    MOV     r5, r1
    BR      r31, vms_algn_rd_done
    MOV     r6, r1
    BR      r31, vms_algn_rd_done
    MOV     r7, r1
    BR      r31, vms_algn_rd_done
    MOV     r8, r1
    BR      r31, vms_algn_rd_done
    MOV     r9, r1
    BR      r31, vms_algn_rd_done
    MOV     r10, r1
    BR      r31, vms_algn_rd_done
    MOV     r11, r1
    BR      r31, vms_algn_rd_done
    MOV     r12, r1
    BR      r31, vms_algn_rd_done
    MOV     r13, r1
    BR      r31, vms_algn_rd_done
    MOV     r14, r1
    BR      r31, vms_algn_rd_done
    MOV     r15, r1
    BR      r31, vms_algn_rd_done
    MOV     r16, r1
    BR      r31, vms_algn_rd_done
    MOV     r17, r1
    BR      r31, vms_algn_rd_done
    MOV     r18, r1
    BR      r31, vms_algn_rd_done
    MOV     r19, r1
    BR      r31, vms_algn_rd_done
    MOV     r20, r1
    BR      r31, vms_algn_rd_done
    MOV     r21, r1
    BR      r31, vms_algn_rd_done
    MOV     r22, r1
    BR      r31, vms_algn_rd_done
    MOV     r23, r1
    BR      r31, vms_algn_rd_done
    MOV     r24, r1
    BR      r31, vms_algn_rd_done
    MOV     r25, r1
    BR      r31, vms_algn_rd_done
    MOV     r26, r1
    BR      r31, vms_algn_rd_done
    MOV     r27, r1
    BR      r31, vms_algn_rd_done
    MOV     r28, r1
    BR      r31, vms_algn_rd_done
    MOV     r29, r1
    BR      r31, vms_algn_rd_done
    MOV     r30, r1
    BR      r31, vms_algn_rd_done
    MOV     r31, r1
    BR      r31, vms_algn_rd_done

    .align 3
vms_algn_wr_tbl:
    HW_MTPR r1, PT_ENT_INT
    BR      r31, vms_algn_wr_done
    HW_MTPR r1, PT_ENT_ARITH
    BR      r31, vms_algn_wr_done
    HW_MTPR r1, PT_ENT_MM
    BR      r31, vms_algn_wr_done
    MOV     r1, r3
    BR      r31, vms_algn_wr_done
    MOV     r1, r4
    BR      r31, vms_algn_wr_done
    MOV     r1, r5
    BR      r31, vms_algn_wr_done
    MOV     r1, r6
    BR      r31, vms_algn_wr_done
    MOV     r1, r7
    BR      r31, vms_algn_wr_done
    MOV     r1, r8
    BR      r31, vms_algn_wr_done
    MOV     r1, r9
    BR      r31, vms_algn_wr_done
    MOV     r1, r10
    BR      r31, vms_algn_wr_done
    MOV     r1, r11
    BR      r31, vms_algn_wr_done
    MOV     r1, r12
    BR      r31, vms_algn_wr_done
    MOV     r1, r13
    BR      r31, vms_algn_wr_done
    MOV     r1, r14
    BR      r31, vms_algn_wr_done
    MOV     r1, r15
    BR      r31, vms_algn_wr_done
    MOV     r1, r16
    BR      r31, vms_algn_wr_done
    MOV     r1, r17
    BR      r31, vms_algn_wr_done
    MOV     r1, r18
    BR      r31, vms_algn_wr_done
    MOV     r1, r19
    BR      r31, vms_algn_wr_done
    MOV     r1, r20
    BR      r31, vms_algn_wr_done
    MOV     r1, r21
    BR      r31, vms_algn_wr_done
    MOV     r1, r22
    BR      r31, vms_algn_wr_done
    MOV     r1, r23
    BR      r31, vms_algn_wr_done
    MOV     r1, r24
    BR      r31, vms_algn_wr_done
    MOV     r1, r25
    BR      r31, vms_algn_wr_done
    MOV     r1, r26
    BR      r31, vms_algn_wr_done
    MOV     r1, r27
    BR      r31, vms_algn_wr_done
    MOV     r1, r28
    BR      r31, vms_algn_wr_done
    MOV     r1, r29
    BR      r31, vms_algn_wr_done
    MOV     r1, r30
    BR      r31, vms_algn_wr_done
    BIS     r31, r31, r31
    BR      r31, vms_algn_wr_done

; -----------------------------------------------------------------------------
; CALL_PAL RSCC (0x9D): Read 64-bit System Cycle Counter ([AARM3] Part II-A Sec. 2.18)
; Workaround/contract for OpenVMS Alpha EXE$WAIT_US: EXE$WAIT_US computes a 64-bit
; target (start + delta) and spins with CMPULE until RSCC > target. Raw 32-bit RPCC
; leaves bits <63:32> zero, hanging forever whenever start + delta wraps past 2^32.
; Maintain a 64-bit monotonic counter in vms_scc_state (<63:32>=wraps, <31:0>=last_pcc).
; -----------------------------------------------------------------------------
vms_rscc_handler:
    RPCC    r8
    ZAPNOT  r8, 0x0F, r8
    LI      r9, vms_scc_state
    HW_LD/VQ r10, 0(r9)
    ZAPNOT  r10, 0x0F, r11
    SRL     r10, 32, r12
    CMPULT  r8, r11, r13
    ADDQ    r12, r13, r12
    SLL     r12, 32, r12
    BIS     r12, r8, v0
    HW_ST/VQ v0, 0(r9)
    HW_REI

; -----------------------------------------------------------------------------
; Translate 64B-aligned target exception stack frame VA (r12) for target mode
; (r10 = 0..3) to PA (r11). Matches pal_ev6_vms.S vms_pal_va_to_pa_nonk_stack
; ([AARM3] Part II-A Sec. 5.3 / Sec. 6.7):
;   - Kernel target (r10 == 0): accept KSEG or valid PTBR mapping; HALT if KSP
;     is invalid.
;   - Non-kernel target (r10 != 0): check write-enable bit (12 + r10), valid,
;     and FOW; on fault, roll back caller SP, back up CHM* PC by 4 so REI
;     retries after paging in the stack page, re-set EV5_ASTRR for ASTs, and
;     deliver SCB_{TNV,ACV,FOW} in Kernel mode.
; Preserves r2..r7, r10, r12, r14; clobbers r8, r9, r11, r13.
; -----------------------------------------------------------------------------
vms_post_scb_stack_va_to_pa:
    SRL     r12, 41, r11
    AND     r11, 3, r11
    CMPEQ   r11, 2, r13                 ; KSEG?
    BEQ     r13, 1f
    BNE     r10, vms_nonk_stk_acv       ; KSEG is never writable from E/S/U
    ZAPNOT  r12, 0x1F, r11
    RET     (r14)
1:  SLL     r12, 21, r13
    SRA     r13, 21, r13
    CMPEQ   r13, r12, r13               ; Canonical 43-bit sign-extension?
    BEQ     r13, 2f
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, 2f
    SLL     r12, 21, r13
    SRL     r13, 54, r13
    S8ADDQ  r13, r11, r11
    HW_LD/VQ r11, 0(r11)                ; L1 PTE
    BLBC    r11, 3f
    SRL     r11, 32, r11
    SLL     r11, 13, r11
    SLL     r12, 31, r13
    SRL     r13, 54, r13
    S8ADDQ  r13, r11, r11
    HW_LD/VQ r11, 0(r11)                ; L2 PTE
    BLBC    r11, 3f
    SRL     r11, 32, r11
    SLL     r11, 13, r11
    SLL     r12, 41, r13
    SRL     r13, 54, r13
    S8ADDQ  r13, r11, r11
    HW_LD/VQ r11, 0(r11)                ; L3 PTE
    BEQ     r10, 5f                     ; Kernel target: only require V=1
    ADDQ    r10, 12, r13                ; Non-kernel write enable = 12 + mode
    SRL     r11, r13, r13
    BLBC    r13, vms_nonk_stk_acv
    BLBC    r11, vms_nonk_stk_tnv
    AND     r11, 4, r13                 ; PTE<FOW>
    BNE     r13, vms_nonk_stk_fow
    BR      r31, 6f
5:  BLBC    r11, vms_ksp_invalid_halt
6:  SRL     r11, 32, r11
    SLL     r11, 13, r11
    LDA     r13, 0x1FFF(r31)
    AND     r12, r13, r13
    BIS     r11, r13, r11
    RET     (r14)
2:  BNE     r10, vms_nonk_stk_acv
vms_ksp_invalid_halt:
    BR      r31, _srm_halt_to_prompt
3:  BEQ     r10, vms_ksp_invalid_halt
    SRL     r11, 8, r13                 ; L1/L2 PTE<KRE>
    BLBC    r13, vms_nonk_stk_acv
vms_nonk_stk_tnv:
    LDA     r8, SCB_TNV(r31)
    BR      r31, vms_nonk_stk_fault
vms_nonk_stk_acv:
    LDA     r8, SCB_ACV(r31)
    BR      r31, vms_nonk_stk_fault
vms_nonk_stk_fow:
    LDA     r8, SCB_FOW(r31)
vms_nonk_stk_fault:
    ; Restore caller SP if we switched modes (old_mode != target_mode)
    HW_MFPR r11, PT_PS
    SRL     r11, 3, r11
    AND     r11, 3, r11                 ; old_mode
    CMPEQ   r11, r10, r13
    BNE     r13, 14f
    CMPEQ   r11, 0, r13
    BNE     r13, 10f
    CMPEQ   r11, 1, r13
    BNE     r13, 11f
    CMPEQ   r11, 2, r13
    BNE     r13, 12f
    HW_MFPR sp, PT_USP
    BR      r31, 14f
10: HW_MFPR sp, PT_KSP
    BR      r31, 14f
11: HW_MFPR sp, PT_ESP
    BR      r31, 14f
12: HW_MFPR sp, PT_SSP
14:
    ; Restore caller PC (backing up by 4 for CHM* so REI retries after page-in)
    HW_MFPR r11, PT_ENT_MM
    HW_MFPR r13, PT_ENT_UNA             ; original SCB offset
    LDA     r9, SCB_CHMK(r31)
    CMPULT  r13, r9, r9
    BNE     r9, 15f
    LDA     r9, (SCB_CHMU + 1)(r31)
    CMPULT  r13, r9, r9
    BEQ     r9, 15f
    SUBQ    r11, 4, r11
    BR      r31, 16f
15: LDA     r9, SCB_KAST(r31)
    CMPULT  r13, r9, r9
    BNE     r9, 16f
    LDA     r9, (SCB_UAST + 1)(r31)
    CMPULT  r13, r9, r9
    BEQ     r9, 16f
    MOV     1, r9
    SLL     r9, r10, r9
    HW_MFPR r13, EV5_ASTRR
    BIS     r13, r9, r13
    HW_MTPR r13, EV5_ASTRR
16: HW_MTPR r11, EV5_EXC_ADDR
    MOV     r12, r9                     ; r4_arg = faulting VA
    MOV     1, r10                      ; r5_arg = write
    BR      r31, vms_post_scb_fault_same_ipl

    .align  3
vms_scc_state:
    .quad   0
