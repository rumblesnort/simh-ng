; pal_console.S: DEC Alpha EV5/EV56 Console & Bootstrap PALcode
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
;   [EV5HRM] Alpha 21164/21164A Hardware Reference Manual (EC-QAEQB-TE):
;            - Ch. 5, Sec. 5.3, Table 5-3: PALcode entry vector offsets 0x0000..0x3FC0
;            - Ch. 5, Sec. 5.1-5.2: IBox/MBox TLB fill & HW_LD/HW_ST/HW_MFPR/HW_MTPR
;   [PALSDG] PALcode for Alpha Microprocessors System Design Guide (EC-QFGLC-TE):
;            - Ch. 5-7: Reset, 3-level PTE page walk, KSEG superpage, SWPPAL flow
;   [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EY-T132E-DP):
;            - Part I, Ch. 6: HALT, CFLUSH, DRAINA, CSERVE, SWPPAL, WTINT, IMB
;            - Part III, Ch. 26: Console environment virtual page table (PTBR)
; =============================================================================

    .align 14                           ; 16 KB alignment required for EV5 PAL_BASE
PAL_CONSOLE_BASE:

; -----------------------------------------------------------------------------
; 0x0000: RESET ([EV5HRM] Table 5-3; [PALSDG] Ch. 2.2)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_RESET
con_reset:
    LI      r8, PAL_CONSOLE_BASE
    HW_MTPR r8, EV5_PAL_BASE            ; [EV5HRM] Sec. 5.1.15: latch PAL_BASE
    BR      r31, con_reset_cont

; -----------------------------------------------------------------------------
; 0x0080: IACCV ([EV5HRM] Table 5-3)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_IACV
con_iaccv:
    BR      r31, con_fatal_trap

; -----------------------------------------------------------------------------
; 0x0100: INTR ([EV5HRM] Table 5-3)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_INTR
con_intr:
    HW_MFPR r8, EV5_INTID
    LI      r9, 0x00000003C8000000
    HW_MTPR r9, EV5_HWINT_CLR           ; Clear latched hardware interrupt bits
    HW_REI

; -----------------------------------------------------------------------------
; 0x0180: ITBM ([EV5HRM] Sec. 5.1.2-5.1.5; [AARM3] Part I Ch. 5)
; Walks 3-level 8KB page table anchored at PT_VMS_PTBR (PALTEMP20) for console
; VA mappings (0x10000000 HWRPB/CRB, 0x20000000 OS secondary bootstrap, low PA)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_ITBM
con_itbm:
    BR      r31, con_itbm_walk

; -----------------------------------------------------------------------------
; 0x0200: DTBM Single ([EV5HRM] Sec. 5.2.3-5.2.4)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_DTBM
con_dtbm:
    BR      r31, con_dtbm_walk

; -----------------------------------------------------------------------------
; 0x0280: DTBM Double ([EV5HRM] Sec. 5.2.3)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_DTBM_D
con_dtbm_d:
    BR      r31, con_dtbm_walk

; -----------------------------------------------------------------------------
; 0x0300: ALGN / 0x0380: DFLT / 0x0400: MCHK / 0x0480: RSVI / 0x0500: TRAP / 0x0580: FDIS
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_ALGN
con_algn:
    BR      r31, con_fatal_trap

    .org PAL_CONSOLE_BASE + PALO_DFLT
con_dflt:
    BR      r31, con_fatal_trap

    .org PAL_CONSOLE_BASE + PALO_MCHK
con_mchk:
    LI      r8, 0x0000000100000000
    HW_MTPR r8, EV5_HWINT_CLR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_RSVI
con_rsvi:
    BR      r31, con_fatal_trap

    .org PAL_CONSOLE_BASE + PALO_TRAP
con_trap:
    HW_MTPR r31, EV5_EXC_SUM
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_FDIS
con_fdis:
    HW_MFPR r8, EV5_ICSR
    LI      r9, (1 << ICSR_FPE_V)
    BIS     r8, r9, r8
    HW_MTPR r8, EV5_ICSR
    HW_REI

; -----------------------------------------------------------------------------
; Out-of-line Console PALcode Subroutines (0x0600..0x1FFF)
; Source: [PALSDG] Ch. 5-7, [AARM3] Part I Ch. 6 & Ch. 5 (3-level page tables)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + 0x0600
con_reset_cont:
    LI      r8, ICSR_INIT_VAL
    HW_MTPR r8, EV5_ICSR                ; Enable SDE, HWE, BSE, FPE, 43b KSEG
    LI      r8, MCSR_INIT_VAL
    HW_MTPR r8, EV5_MCSR                ; Enable 43b KSEG on MBox
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ALT_MODE
    HW_MTPR r31, EV5_ITB_ASN
    HW_MTPR r31, EV5_DTB_ASN
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    MOV     31, r8
    HW_MTPR r8, EV5_IPL                 ; IPL = 31 during early init
    LI      r8, (1 << CC_CTL_ENB_BIT)
    HW_MTPR r8, EV5_CC_CTL
    BR      r31, _resident_srom_entry   ; Hand off to resident SRM console bringup

; Console 3-level physical page table walker for ITBM ([EV5HRM] Sec. 5.1.3)
; Uses PAL shadow regs r8..r14, r25 cleanly without modifying architectural state.
con_itbm_walk:
    HW_MFPR r8, EV5_EXC_ADDR            ; r8 = faulting PC
    SRL     r8, 41, r9
    AND     r9, 3, r9                   ; Check bits <42:41> == 2 (KSEG)
    CMPEQ   r9, 2, r10
    BNE     r10, 1f                     ; KSEG superpage handles itself if SPE=2
    HW_MFPR r11, PT_VMS_PTBR            ; r11 = L1 page table physical base
    BEQ     r11, con_identity_itb       ; If PTBR==0 before SRM setup, identity-map 1:1
    ; L1 index = VA<42:33> * 8
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, con_fatal_trap         ; L1 PTE invalid
    SRL     r12, 32, r12
    SLL     r12, 13, r11                ; r11 = L2 table PA
    ; L2 index = VA<32:23> * 8
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, con_fatal_trap
    SRL     r12, 32, r12
    SLL     r12, 13, r11                ; r11 = L3 table PA
    ; L3 index = VA<22:13> * 8
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, con_fatal_trap
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI
1:  ; KSEG manual fill fallback (Kernel-only R/W/X)
    ZAPNOT  r8, 0x1F, r9                ; 40-bit PA<39:0>
    SRL     r9, 13, r9
    SLL     r9, 32, r9
    LI      r10, 0x1111                 ; KRE|KWE|ASM|V
    BIS     r9, r10, r12
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI
con_identity_itb:
    ZAPNOT  r8, 0x1F, r9
    SRL     r9, 13, r9
    SLL     r9, 32, r9
    LI      r10, 0x1111                 ; KRE|KWE|ASM|V
    BIS     r9, r10, r12
    HW_MTPR r8, EV5_ITB_TAG
    HW_MTPR r12, EV5_ITB_PTE
    HW_REI

; Console 3-level physical page table walker for DTBM ([EV5HRM] Sec. 5.2.3)
con_dtbm_walk:
    HW_MFPR r8, EV5_VA                  ; r8 = faulting data VA
    SRL     r8, 41, r9
    AND     r9, 3, r9
    CMPEQ   r9, 2, r10
    BNE     r10, con_identity_dtb
    HW_MFPR r11, PT_VMS_PTBR
    BEQ     r11, con_identity_dtb
    SLL     r8, 21, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, con_fatal_trap
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 31, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, con_fatal_trap
    SRL     r12, 32, r12
    SLL     r12, 13, r11
    SLL     r8, 41, r9
    SRL     r9, 54, r9
    S8ADDQ  r9, r11, r10
    HW_LD/VQ r12, 0(r10)
    BLBC    r12, con_fatal_trap
    HW_MTPR r12, EV5_DTB_PTE            ; Load DTB_PTE BEFORE DTB_TAG!
    HW_MTPR r8, EV5_DTB_TAG
    HW_REI
con_identity_dtb:
    ZAPNOT  r8, 0x1F, r9
    SRL     r9, 13, r9
    SLL     r9, 32, r9
    LI      r10, 0x1111                 ; KRE|KWE|ASM|V
    BIS     r9, r10, r12
    HW_MTPR r12, EV5_DTB_PTE
    HW_MTPR r8, EV5_DTB_TAG
    HW_REI

; SWPPAL Common Switch Handler ([AARM3] Part I Sec. 6.5; [PALSDG] Ch. 6)
; Inputs:
;   a0 (r16) = PALcode type (0=Console, 1=VMS, 2=OSF/1) OR custom PAL_BASE >= 0x4000
;   a1 (r17) = Return PC after switch (new EXC_ADDR)
;   a2 (r18) = New HWPCB physical address (pcbb)
;   a3 (r19) = VPTPTR (for OSF/1) / SysPtbr or arg (for VMS)
; Outputs:
;   v0 (r0)  = 0 on success, -1 on unsupported type
;   Transfers execution via HW_REI to a1 in target PALcode environment.
con_swppal_exec:
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    CMPEQ   a0, PALTYPE_CONSOLE, r8
    BNE     r8, 10f
    CMPEQ   a0, PALTYPE_OPENVMS, r8
    BNE     r8, 20f
    CMPEQ   a0, PALTYPE_OSF1, r8
    BNE     r8, 30f
    ; Check custom PAL_BASE >= 0x4000 (16KB aligned physical address)
    LI      r9, 0x4000
    CMPULT  a0, r9, r8
    BNE     r8, 99f
    SUBQ    r9, 1, r9
    BIC     a0, r9, r8
    HW_MTPR r8, EV5_PAL_BASE
    MOV     0, v0
    BIC     a1, 3, r8
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

10: ; Switch to Console PALcode
    LI      r8, PAL_CONSOLE_BASE
    HW_MTPR r8, EV5_PAL_BASE
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    MOV     31, r8
    HW_MTPR r8, EV5_IPL
    MOV     0, v0
    BIC     a1, 3, r8
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

20: ; Switch to OpenVMS PALcode ([AARM3] Part II-A; [PALSDG] Ch. 6)
    LI      r8, PAL_VMS_BASE
    HW_MTPR r8, EV5_PAL_BASE
    HW_MTPR a2, PT_PCBB
    BEQ     a2, 21f
    HW_LD/VQ r8, VMS_PCB_KSP(a2)
    HW_MTPR r8, PT_KSP
    MOV     r8, sp
    HW_LD/VQ r8, VMS_PCB_ESP(a2)
    HW_MTPR r8, PT_ESP
    HW_LD/VQ r8, VMS_PCB_SSP(a2)
    HW_MTPR r8, PT_SSP
    HW_LD/VQ r8, VMS_PCB_USP(a2)
    HW_MTPR r8, PT_USP
    HW_LD/VQ r8, VMS_PCB_PTBR(a2)
    SLL     r8, 13, r8
    HW_MTPR r8, PT_VMS_PTBR
    HW_LD/VQ r8, VMS_PCB_ASN(a2)
    SLL     r8, 4, r9
    HW_MTPR r9, EV5_ITB_ASN
    SLL     r8, 57, r9
    HW_MTPR r9, EV5_DTB_ASN
    HW_LD/VQ r8, VMS_PCB_UNQ(a2)
    HW_MTPR r8, PT_UNIQUE
    HW_LD/VQ r8, VMS_PCB_FEN(a2)
    AND     r8, 1, r9
    SLL     r9, ICSR_FPE_V, r9
    HW_MFPR r10, EV5_ICSR
    LI      r11, (1 << ICSR_FPE_V)
    BIC     r10, r11, r10
    BIS     r10, r9, r10
    HW_MTPR r10, EV5_ICSR
21:
    BEQ     a3, 22f
    HW_MTPR a3, EV5_IVPTBR
    HW_MTPR a3, EV5_MVPTBR
22:
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    MOV     31, r8
    HW_MTPR r8, EV5_IPL
    LI      r8, (31 << 8)               ; PS<12:8> = IPL 31, CM=0 (Kernel)
    HW_MTPR r8, PT_PS
    MOV     0, v0
    BIC     a1, 3, r8
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

30: ; Switch to Tru64 / OSF/1 PALcode ([AARM3] Part I Sec. 6.5 & Part II-B)
    LI      r8, PAL_OSF1_BASE
    HW_MTPR r8, EV5_PAL_BASE
    HW_MTPR a2, PT_PCBB
    BEQ     a2, 31f
    HW_LD/VQ r8, OSF_PCB_KSP(a2)
    HW_MTPR r8, PT_KSP
    MOV     r8, sp
    HW_LD/VQ r8, OSF_PCB_USP(a2)
    HW_MTPR r8, PT_USP
    HW_LD/VQ r8, OSF_PCB_PTBR(a2)
    HW_MTPR r8, PT_PTBR
    SLL     r8, 13, r9
    HW_MTPR r9, PT_VMS_PTBR             ; Keep byte PA copy synced for console/debug
    HW_LD/V r8, OSF_PCB_PCC(a2)
    RPCC    r9
    SUBL    r8, r9, r8
    SLL     r8, 32, r8
    HW_MTPR r8, EV5_CC
    HW_LD/V r8, OSF_PCB_ASN(a2)
    AND     r8, 0x7F, r8
    SLL     r8, 4, r9
    HW_MTPR r9, EV5_ITB_ASN
    SLL     r8, 57, r9
    HW_MTPR r9, EV5_DTB_ASN
    HW_LD/VQ r8, OSF_PCB_UNIQUE(a2)
    HW_MTPR r8, PT_UNIQUE
    HW_LD/VQ r8, OSF_PCB_FLAGS(a2)
    AND     r8, 1, r9
    SLL     r9, ICSR_FPE_V, r9
    HW_MFPR r10, EV5_ICSR
    LI      r11, (1 << ICSR_FPE_V)
    BIC     r10, r11, r10
    BIS     r10, r9, r10
    HW_MTPR r10, EV5_ICSR
31:
    HW_MTPR a3, EV5_IVPTBR
    HW_MTPR a3, EV5_MVPTBR
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    MOV     7, r8
    HW_MTPR r8, PT_PS                   ; OSF/1 PS: Kernel (bit 3=0), IPL=7
    MOV     31, r8
    HW_MTPR r8, EV5_IPL                 ; Hardware IPL = 31 (IPL_1F)
    MOV     0, v0
    BIC     a1, 3, r8
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

99:
    LI      v0, -1
    HW_REI

con_fatal_trap:
    HW_MFPR a0, EV5_EXC_ADDR
    HW_MFPR a1, EV5_VA
    HW_MFPR a2, EV5_MM_STAT
    BR      r31, _srm_console_trap_halt

; -----------------------------------------------------------------------------
; Privileged CALL_PAL Vector Table (0x2000..0x2FC0)
; Source: [EV5HRM] Table 5-3; [AARM3] Part I Ch. 6
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x00 << 6)
    ; HALT (0x00): return to SRM console monitor
    BR      r31, _srm_halt_to_prompt

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x01 << 6)
    ; CFLUSH (0x01): cache flush barrier
    MB
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x02 << 6)
    ; DRAINA (0x02): drain aborts / memory barrier
    MB
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x03 << 6)
    ; LDQP (0x03): physical quadword read *(uint64 *)(a0 & ~7)
    BIC     a0, 7, r8
    HW_LD/VQ v0, 0(r8)
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x04 << 6)
    ; STQP (0x04): physical quadword write *(uint64 *)(a0 & ~7) = a1
    BIC     a0, 7, r8
    HW_ST/VQ a1, 0(r8)
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x05 << 6)
    BR      r31, vms_swpctx_handler     ; 0x05 SWPCTX

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x06 << 6)
    ; MFPR_ASN (0x06): EV5_ITB_ASN<10:4> (EV5_DTB_ASN is write-only per [EV5HRM] Table 5-2)
    HW_MFPR v0, EV5_ITB_ASN
    SRL     v0, 4, v0
    AND     v0, 0x7F, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x07 << 6)
    BR      r31, vms_mtpr_asten_handler ; 0x07 MTPR_ASTEN

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x08 << 6)
    BR      r31, vms_mtpr_astsr_handler ; 0x08 MTPR_ASTSR

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x09 << 6)
    ; CSERVE (0x09): Console service hook
    ; a0 == 0x43 routes through SRM CRB dispatcher if invoked from assembly
    BR      r31, _srm_cserve_dispatch

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x0A << 6)
    ; SWPPAL (0x0A)
    BR      r31, con_swppal_exec

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x0B << 6)
    ; MFPR_FEN (0x0B)
    HW_MFPR v0, EV5_ICSR
    SRL     v0, ICSR_FPE_V, v0
    AND     v0, 1, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x0C << 6)
    ; MTPR_FEN (0x0C)
    AND     a0, 1, r8
    SLL     r8, ICSR_FPE_V, r8
    HW_MFPR r9, EV5_ICSR
    LI      r10, (1 << ICSR_FPE_V)
    BIC     r9, r10, r9
    BIS     r9, r8, r9
    HW_MTPR r9, EV5_ICSR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x0D << 6)
    ; MTPR_IPIR (0x0D)
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x0E << 6)
    ; MFPR_IPL (0x0E)
    HW_MFPR v0, EV5_IPL
    AND     v0, 0x1F, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x0F << 6)
    ; MTPR_IPL (0x0F)
    HW_MFPR v0, EV5_IPL
    AND     v0, 0x1F, v0
    AND     a0, 0x1F, r8
    HW_MTPR r8, EV5_IPL
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x10 << 6)
    ; MFPR_MCES (0x10)
    HW_MFPR v0, PT_MCES
    AND     v0, 0x1F, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x11 << 6)
    ; MTPR_MCES (0x11)
    HW_MFPR r8, PT_MCES
    AND     a0, 7, r9
    BIC     r8, r9, r8
    AND     a0, 0x18, r9
    BIS     r8, r9, r8
    HW_MTPR r8, PT_MCES
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x12 << 6)
    ; MFPR_PCBB (0x12)
    HW_MFPR v0, PT_PCBB
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x13 << 6)
    ; MFPR_PRBR (0x13)
    HW_MFPR v0, PT_SYSVAL
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x14 << 6)
    ; MTPR_PRBR (0x14)
    HW_MTPR a0, PT_SYSVAL
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x15 << 6)
    ; MFPR_PTBR (0x15): returns current L1 page table PFN ([AARM3] Part II-A Ch. 4)
    HW_MFPR v0, PT_VMS_PTBR
    SRL     v0, 13, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x16 << 6)
    ; MFPR_SCBB (0x16)
    HW_MFPR v0, PT_SCBB
    SRL     v0, 13, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x17 << 6)
    ; MTPR_SCBB (0x17): Set OpenVMS SCB physical base & activate OpenVMS PALcode
    ; INTENTIONAL QUIRK ([AARM3] Part II-A Ch. 5): Real DEC SRM runs OpenVMS PALcode
    ; by default (pal_revision == palcode_avail[0] == palcode_avail[1]), so OpenVMS
    ; APB.EXE installs its SCB via MTPR_SCBB without ever calling SWPPAL(1).
    SLL     a0, 13, r8
    HW_MTPR r8, PT_SCBB
    BEQ     r8, 1f
    HW_MFPR r9, EV5_IPL
    AND     r9, 0x1F, r9
    SLL     r9, 8, r9
    HW_MTPR r9, PT_PS                   ; Sync OpenVMS PS<12:8> = current EV5 IPL, CM=0
    LI      r9, PAL_VMS_BASE
    HW_MTPR r9, EV5_PAL_BASE            ; Activate full OpenVMS PALcode vectors
1:  HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x18 << 6)
    ; MTPR_SIRR (0x18)
    AND     a0, 0xF, r8
    BEQ     r8, 1f
    MOV     1, r9
    SLL     r9, r8, r9
    SLL     r9, 3, r9
    HW_MFPR r10, EV5_SIRR
    BIS     r10, r9, r10
    HW_MTPR r10, EV5_SIRR
1:  HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x19 << 6)
    ; MFPR_SISR (0x19)
    HW_MFPR v0, EV5_SIRR
    SRL     v0, 3, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x1A << 6)
    ; MFPR_TBCHK (0x1A)
    MOV     1, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x1B << 6)
    ; MTPR_TBIA (0x1B)
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x1C << 6)
    ; MTPR_TBIAP (0x1C)
    HW_MTPR r31, EV5_ITB_IAP
    HW_MTPR r31, EV5_DTB_IAP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x1D << 6)
    ; MTPR_TBIS (0x1D)
    HW_MTPR a0, EV5_ITB_IS
    HW_MTPR a0, EV5_DTB_IS
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x1E << 6)
    HW_MFPR v0, PT_ESP                  ; 0x1E MFPR_ESP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x1F << 6)
    HW_MTPR a0, PT_ESP                  ; 0x1F MTPR_ESP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x20 << 6)
    HW_MFPR v0, PT_SSP                  ; 0x20 MFPR_SSP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x21 << 6)
    HW_MTPR a0, PT_SSP                  ; 0x21 MTPR_SSP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x22 << 6)
    HW_MFPR v0, PT_USP                  ; 0x22 MFPR_USP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x23 << 6)
    HW_MTPR a0, PT_USP                  ; 0x23 MTPR_USP
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x24 << 6)
    ; MTPR_TBISD (0x24)
    HW_MTPR a0, EV5_DTB_IS
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x25 << 6)
    ; MTPR_TBISI (0x25)
    HW_MTPR a0, EV5_ITB_IS
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x26 << 6)
    HW_MFPR v0, EV5_ASTEN               ; 0x26 MFPR_ASTEN
    AND     v0, 0xF, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x27 << 6)
    HW_MFPR v0, EV5_ASTRR               ; 0x27 MFPR_ASTSR
    AND     v0, 0xF, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x29 << 6)
    ; MFPR_VTBR (0x29): EV5_IVPTBR is RW (EV5_MVPTBR is write-only per [EV5HRM] Table 5-2)
    HW_MFPR v0, EV5_IVPTBR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x2A << 6)
    ; MTPR_VTBR (0x2A)
    HW_MTPR a0, EV5_IVPTBR
    HW_MTPR a0, EV5_MVPTBR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x2B << 6)
    ; MTPR_PERFMON (0x2B)
    HW_MTPR a0, EV5_PMCTR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x2E << 6)
    ; MTPR_DATFX (0x2E)
    HW_MTPR a0, PT_SCRATCH
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x30 << 6)
    ; MFPR_VIRBND (0x30)
    HW_MFPR v0, PT_VIRBND
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x31 << 6)
    ; MTPR_VIRBND (0x31)
    HW_MTPR a0, PT_VIRBND
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x32 << 6)
    ; MFPR_SYSPTBR (0x32)
    HW_MFPR v0, PT_SYSPTBR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x33 << 6)
    ; MTPR_SYSPTBR (0x33) for OpenVMS ([AARM3] Part II-A Ch. 2)
    HW_MTPR a0, PT_SYSPTBR
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x35 << 6)
    ; SWPIPL (0x35): a0 = 0..7 -> return prior PS<2:0> in v0
    HW_MFPR r8, PT_PS
    AND     r8, 7, v0
    AND     a0, 7, r9
    HW_MTPR r9, PT_PS
    CMPEQ   r9, 7, r10
    MOV     r9, r11
    BEQ     r10, 1f
    MOV     31, r11
1:  HW_MTPR r11, EV5_IPL
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x36 << 6)
    ; RDPS (0x36)
    HW_MFPR v0, PT_PS
    AND     v0, 0xF, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x3C << 6)
    ; WHAMI (0x3C)
    HW_MFPR v0, PT_WHAMI
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x3E << 6)
    ; WTINT (0x3E): wait for interrupt
    MOV     0, v0
    HW_REI

    .org PAL_CONSOLE_BASE + PALO_CALLPR + (0x3F << 6)
    ; MFPR_WHAMI (0x3F)
    HW_MFPR v0, PT_WHAMI
    HW_REI

; -----------------------------------------------------------------------------
; Unprivileged CALL_PAL Vector Table (0x3000..0x3FC0)
; -----------------------------------------------------------------------------
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x00 << 6)
    ; BPT (0x80)
    BR      r31, _srm_halt_to_prompt

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x01 << 6)
    ; BUGCHK (0x81)
    BR      r31, _srm_halt_to_prompt

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x02 << 6)
    LDA     r8, SCB_CHME(r31)           ; 0x82 CHME
    MOV     1, r10
    BR      r31, vms_chm_dispatch

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x03 << 6)
    LDA     r8, SCB_CHMK(r31)           ; 0x83 CHMK
    MOV     0, r10
    BR      r31, vms_chm_dispatch

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x04 << 6)
    LDA     r8, SCB_CHMS(r31)           ; 0x84 CHMS
    MOV     2, r10
    BR      r31, vms_chm_dispatch

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x05 << 6)
    LDA     r8, SCB_CHMU(r31)           ; 0x85 CHMU
    MOV     3, r10
    BR      r31, vms_chm_dispatch

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x06 << 6)
    ; IMB (0x86): Instruction memory barrier ([AARM3] Ch. 6)
    MB
    HW_REI

    ; Forward OpenVMS unprivileged CALL_PALs used by APB/bootloaders while in Console PAL
    ; Source: [AARM3] Part II-A, Ch. 2 & 5 (OpenVMS PALcode is co-resident with Console PAL)
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x07 << 6)
    BR      r31, vms_insqhil_handler    ; 0x87 INSQHIL
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x08 << 6)
    BR      r31, vms_insqtil_handler    ; 0x88 INSQTIL
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x09 << 6)
    BR      r31, vms_insqhiq_handler    ; 0x89 INSQHIQ
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x0A << 6)
    BR      r31, vms_insqtiq_handler    ; 0x8A INSQTIQ
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x0B << 6)
    BR      r31, vms_insquel_handler    ; 0x8B INSQUEL
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x0C << 6)
    BR      r31, vms_insqueq_handler    ; 0x8C INSQUEQ
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x0D << 6)
    BR      r31, vms_insqueld_handler   ; 0x8D INSQUELD
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x0E << 6)
    BR      r31, vms_insqueqd_handler   ; 0x8E INSQUEQD
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x0F << 6)
    ; PROBER (0x8F): ([AARM3] Part II-A Sec. 2.7)
    MOV     0, r8
    BR      r31, vms_probe_handler
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x10 << 6)
    ; PROBEW (0x90)
    MOV     1, r8
    BR      r31, vms_probe_handler
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x11 << 6)
    ; RD_PS (0x91)
    HW_MFPR v0, PT_PS
    HW_REI
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x12 << 6)
    BR      r31, vms_rei_handler        ; 0x92 REI
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x13 << 6)
    BR      r31, vms_remqhil_handler    ; 0x93 REMQHIL
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x14 << 6)
    BR      r31, vms_remqtil_handler    ; 0x94 REMQTIL
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x15 << 6)
    BR      r31, vms_remqhiq_handler    ; 0x95 REMQHIQ
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x16 << 6)
    BR      r31, vms_remqtiq_handler    ; 0x96 REMQTIQ
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x17 << 6)
    BR      r31, vms_remquel_handler    ; 0x97 REMQUEL
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x18 << 6)
    BR      r31, vms_remqueq_handler    ; 0x98 REMQUEQ
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x19 << 6)
    BR      r31, vms_remqueld_handler   ; 0x99 REMQUELD
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x1A << 6)
    BR      r31, vms_remqueqd_handler   ; 0x9A REMQUEQD
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x1B << 6)
    BR      r31, vms_swasten_handler    ; 0x9B SWASTEN
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x1C << 6)
    ; WR_PS_SW (0x9C)
    HW_MFPR r8, PT_PS
    BIC     r8, 3, r8
    AND     a0, 3, r9
    BIS     r8, r9, r8
    HW_MTPR r8, PT_PS
    HW_REI
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x1D << 6)
    ; RSCC (0x9D)
    RPCC    v0
    HW_REI
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x1E << 6)
    HW_MFPR v0, PT_UNIQUE               ; 0x9E RD_UNQ
    HW_REI
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x1F << 6)
    HW_MTPR a0, PT_UNIQUE               ; 0x9F WR_UNQ
    HW_REI
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x20 << 6)
    BR      r31, vms_amovrr_handler     ; 0xA0 AMOVRR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x21 << 6)
    BR      r31, vms_amovrm_handler     ; 0xA1 AMOVRM
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x22 << 6)
    BR      r31, vms_insqhil_handler    ; 0xA2 INSQHILR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x23 << 6)
    BR      r31, vms_insqtil_handler    ; 0xA3 INSQTILR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x24 << 6)
    BR      r31, vms_insqhiq_handler    ; 0xA4 INSQHIQR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x25 << 6)
    BR      r31, vms_insqtiq_handler    ; 0xA5 INSQTIQR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x26 << 6)
    BR      r31, vms_remqhil_handler    ; 0xA6 REMQHILR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x27 << 6)
    BR      r31, vms_remqtil_handler    ; 0xA7 REMQTILR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x28 << 6)
    BR      r31, vms_remqhiq_handler    ; 0xA8 REMQHIQR
    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x29 << 6)
    BR      r31, vms_remqtiq_handler    ; 0xA9 REMQTIQR

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x2A << 6)
    ; GENTRAP (0xAA)
    BR      r31, _srm_halt_to_prompt

    .org PAL_CONSOLE_BASE + PALO_CALLUNPR + (0x2E << 6)
    ; CLRFEN (0xAE)
    HW_MFPR r8, EV5_ICSR
    LI      r9, (1 << ICSR_FPE_V)
    BIC     r8, r9, r8
    HW_MTPR r8, EV5_ICSR
    HW_REI

    .org PAL_CONSOLE_BASE + 0x4000
PAL_CONSOLE_END:
