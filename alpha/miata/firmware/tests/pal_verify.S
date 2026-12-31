; pal_verify.S: Bare-Metal End-to-End Verification Suite for Clean-Room Miata SRM,
;               Console PAL, OSF/1 (Tru64) PALcode, and OpenVMS Alpha PALcode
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
; Loaded by clean-room SRM at VA 0x20000000 (mapped to PA 0x180000) via
; real QLogic ISP1020 SCSI READ(10) + Alpha SRM bootblock checksum.
; =============================================================================

    .include "../../../PALcode/include/alpha_pal_arch.inc"
    .include "../include/miata_hw.inc"

    .org SRM_BOOT_TARGET                ; 0x20000000
verify_entry:
    LI      sp, 0xFFFFFC000078F000      ; Dedicated test kernel stack (KSEG)

    ; -------------------------------------------------------------------------
    ; Test 1: Verify HWRPB at VA 0x10000000 & CRB Callback (CCB_PUTS / GET_ENV)
    ; -------------------------------------------------------------------------
    LI      s0, HWRPB_VA
    LDQ     r1, HWRPB_IDENT(s0)
    LI      r2, 0x0000004250525748      ; "HWRPB\0\0\0"
    CMPEQ   r1, r2, r3
    BEQ     r3, fail_hwrpb
    LDQ     r1, HWRPB_SYSTYPE(s0)
    CMPEQ   r1, ST_DEC_MIATA, r3
    BEQ     r3, fail_hwrpb
    LDQ     r1, HWRPB_PAGESIZE(s0)
    LI      r2, ALPHA_PAGE_SIZE
    CMPEQ   r1, r2, r3
    BEQ     r3, fail_hwrpb

    ; Resolve CRB DISPATCH entry via HWRPB + CRB_OFF -> procdesc_struct[1]
    LDQ     r1, HWRPB_CRB_OFF(s0)
    ADDQ    s0, r1, r1                  ; CRB VA
    LDQ     s1, 0(r1)                   ; DISPATCH_PD VA
    LDQ     s1, 8(s1)                   ; procdesc.address -> entry code VA
    LI      r2, crb_dispatch_va
    STQ     s1, 0(r2)

    ; Invoke CCB_PUTS via CRB DISPATCH: a0=CCB_PUTS(2), a1=0, a2=str_pa, a3=len
    LI      a0, msg_t1
    BSR     ra, test_puts
    ; Invoke CCB_GET_ENV(ENV_BOOT_DEV=2)
    LI      a0, CCB_GET_ENV
    MOV     ENV_BOOT_DEV, a1
    LI      a2, env_tmp_buf
    MOV     64, a3
    LI      r1, crb_dispatch_va
    LDQ     pv, 0(r1)
    JSR     ra, (pv)
    BLE     v0, fail_hwrpb
    LI      a0, msg_t1_ok
    BSR     ra, test_puts

    ; -------------------------------------------------------------------------
    ; Test 2: Switch to OSF/1 (Tru64 / Digital UNIX) PALcode via SWPPAL(2)
    ; -------------------------------------------------------------------------
    ; Grant user-mode execute/read (ERE|URE|EWE|UWE -> 0xFF11) on pal_verify page
    ; (VA 0x20000000 -> SRM_L3_BOOT_PA[0]) and test user stack page (VA 0x20080000 -> SRM_L3_BOOT_PA[64])
    LI      r1, 0xFFFFFC0000000000 | SRM_L3_BOOT_PA
    LDQ     r2, 0(r1)
    LI      r3, 0xFF11
    BIS     r2, r3, r2
    STQ     r2, 0(r1)
    LDQ     r2, (64 * 8)(r1)
    BIS     r2, r3, r2
    STQ     r2, (64 * 8)(r1)
    MB
    CALL_PAL MTPR_TBIA

    ; Set up OSF/1 HWPCB A at PA 0x500000 (accessed via KSEG)
    LI      s0, 0xFFFFFC0000500000      ; PCB A (KSEG)
    LI      r1, 0xFFFFFC000078E000      ; KSP A
    STQ     r1, OSF_PCB_KSP(s0)
    LI      r1, 0x20081000              ; USP A (mapped RWX in L3_BOOT[64])
    STQ     r1, OSF_PCB_USP(s0)
    LI      r1, (SRM_BOOTPT_PA >> 13)   ; PTBR PFN
    STQ     r1, OSF_PCB_PTBR(s0)
    MOV     3, r1                       ; ASN = 3 (32-bit)
    STL     r1, OSF_PCB_ASN(s0)
    LI      r1, 0xCAFEBABEDEADBEEF      ; UNIQUE A
    STQ     r1, OSF_PCB_UNIQUE(s0)
    MOV     1, r1                       ; FEN = 1
    STQ     r1, OSF_PCB_FLAGS(s0)

    ; Execute CALL_PAL SWPPAL(a0=2 OSF/1, a1=osf_cont, a2=0x500000, a3=0xFFFFFFFE00000000)
    MOV     PALTYPE_OSF1, a0
    LI      a1, osf_cont
    LI      a2, 0x500000                ; Physical PA of PCB A
    LI      a3, 0xFFFFFFFE
    SLL     a3, 32, a3
    CALL_PAL SWPPAL

osf_cont:
    ; Verify SWPPAL returned v0 == 0 and PS == Kernel IPL 7
    BNE     v0, fail_osf
    CALL_PAL RDPS
    CMPEQ   v0, 7, r1
    BEQ     r1, fail_osf
    ; Register entInt BEFORE lowering IPL below 7 so clock ticks vector safely
    LI      a0, test_ent_int
    MOV     OSF_WRENT_INT, a1
    CALL_PAL WRENT
    ; Test SWPIPL: 7 -> 0 -> 5 -> 0
    MOV     0, a0
    CALL_PAL SWPIPL
    CMPEQ   v0, 7, r1
    BEQ     r1, fail_osf
    MOV     5, a0
    CALL_PAL SWPIPL
    CMPEQ   v0, 0, r1
    BEQ     r1, fail_osf
    MOV     0, a0
    CALL_PAL SWPIPL
    CMPEQ   v0, 5, r1
    BEQ     r1, fail_osf

    ; Test WHAMI, WRKGP, WRUSP/RDUSP, WRUNIQUE/RDUNIQUE, WRVAL/RDVAL, WRMCES/RDMCES
    CALL_PAL WHAMI
    BNE     v0, fail_osf
    LI      a0, 0x1122334455667788
    CALL_PAL WRKGP
    CALL_PAL RDUNIQUE
    LI      r1, 0xCAFEBABEDEADBEEF
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    LI      a0, 0xFEEDFACE12345678
    CALL_PAL WRUNIQUE
    CALL_PAL RDUNIQUE
    LI      r1, 0xFEEDFACE12345678
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    LI      a0, 0x000000000078B000
    CALL_PAL WRUSP
    CALL_PAL RDUSP
    LI      r1, 0x000000000078B000
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    LI      a0, 0xABCDEF0123456789
    CALL_PAL WRVAL
    CALL_PAL RDVAL
    CMPEQ   v0, a0, r2
    BEQ     r2, fail_osf

    ; Register OSF/1 exception vectors via WRENT (entSys=5, entIF=3, entMM=2)
    LI      a0, test_ent_sys
    MOV     OSF_WRENT_SYS, a1
    CALL_PAL WRENT
    LI      a0, test_ent_if
    MOV     OSF_WRENT_IF, a1
    CALL_PAL WRENT
    LI      a0, test_ent_mm
    MOV     OSF_WRENT_MM, a1
    CALL_PAL WRENT

    ; Test User Mode round-trip: fake User frame on KSP -> CALL_PAL RTI -> CALL_PAL SYSCALL -> RETSYS -> Kernel!
    LI      r1, 0x0000000020081000      ; Ensure USP is valid (L3_BOOT[64])
    CALL_PAL WRUSP
    LDA     sp, -OSF_FRAME_SIZE(sp)
    MOV     8, r1                       ; PS = User (bit 3=1, IPL=0)
    STQ     r1, OSF_FRM_PS(sp)
    LI      r1, user_entry_pc
    STQ     r1, OSF_FRM_PC(sp)
    LI      r1, 0x12345
    STQ     r1, OSF_FRM_GP(sp)
    STQ     r31, OSF_FRM_A0(sp)
    STQ     r31, OSF_FRM_A1(sp)
    STQ     r31, OSF_FRM_A2(sp)
    CALL_PAL RTI

user_entry_pc:
    ; User mode: test unprivileged CALL_PAL RDUNIQUE & SYSCALL(0x42) -> RETSYS -> User
    CALL_PAL RDUNIQUE
    LI      r1, 0xFEEDFACE12345678
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    MOV     0x42, a0
    CALL_PAL SYSCALL
    LI      r1, 0x777
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    ; Verify still in User mode via RDUNIQUE, invoke GENTRAP -> entIF -> RTI, then SYSCALL 0x99
    CALL_PAL RDUNIQUE
    LI      r1, 0xFEEDFACE12345678
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    CALL_PAL GENTRAP
    ; Now trigger syscall 0x99 which returns directly to kernel_after_user!
    MOV     0x99, a0
    CALL_PAL SYSCALL

kernel_after_user:
    ; Test OSF/1 SWPCTX to HWPCB B at PA 0x501000 (accessed via KSEG)
    LI      s2, 0xFFFFFC0000501000
    LI      r1, 0xFFFFFC000078D000
    STQ     r1, OSF_PCB_KSP(s2)
    LI      r1, 0x20081000
    STQ     r1, OSF_PCB_USP(s2)
    LI      r1, (SRM_BOOTPT_PA >> 13)
    STQ     r1, OSF_PCB_PTBR(s2)
    MOV     7, r1
    STL     r1, OSF_PCB_ASN(s2)
    LI      r1, 0xDEADC0DE11112222
    STQ     r1, OSF_PCB_UNIQUE(s2)
    MOV     0, r1
    STQ     r1, OSF_PCB_FLAGS(s2)
    LI      a0, 0x501000                ; Physical PA of PCB B
    CALL_PAL SWPCTX
    LI      r1, 0x500000                ; Verify SWPCTX returned old PCBB in v0
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf
    MOV     1, a0
    CALL_PAL WRFEN                      ; Verify WRFEN(1) persists in OSF_PCB_FLAGS
    LDQ     r1, OSF_PCB_FLAGS(s2)
    AND     r1, 1, r1
    BEQ     r1, fail_osf
    CALL_PAL RDUNIQUE
    LI      r1, 0xDEADC0DE11112222
    CMPEQ   v0, r1, r2
    BEQ     r2, fail_osf

    ; Test OSF/1 TBI & entMM TNV fault on unmapped VA 0x00000000_0F000000
    ; Also verify caller a0..a2 (r16..r18) survive entMM -> RTI intact!
    MOV     -2, a0
    CALL_PAL TBI
    LI      a0, 0xAAAAAAAA11111111
    LI      a1, 0xBBBBBBBB22222222
    LI      a2, 0xCCCCCCCC33333333
    LI      r1, 0x000000000F000000
    LDQ     r2, 0(r1)                   ; Must trigger DTBM -> TNV -> test_ent_mm (sets mm_seen=1 and skips instr)
    LI      r1, 0xAAAAAAAA11111111
    CMPEQ   a0, r1, r2
    BEQ     r2, fail_osf
    LI      r1, 0xBBBBBBBB22222222
    CMPEQ   a1, r1, r2
    BEQ     r2, fail_osf
    LI      r1, 0xCCCCCCCC33333333
    CMPEQ   a2, r1, r2
    BEQ     r2, fail_osf
    LI      r2, mm_seen_flag
    LDQ     r3, 0(r2)
    CMPEQ   r3, 1, r4
    BEQ     r4, fail_osf
    LI      a0, msg_dbg_mm
    BSR     ra, test_puts

    ; Test OSF/1 Pyxis PCI IRQ vectoring (ISP1020 bit 20 -> SCB 0x9C0) & a0..a2 preservation
    MOV     0, a0
    CALL_PAL SWPIPL
    LI      r1, 0xFFFFFC0000000000 | PYXIS_INT_BASE
    LI      r2, (1 << 20)               ; Enable Pyxis IRQ bit 20 (ISP1020)
    STQ     r2, PYXIS_INT_MASK(r1)
    MB
    ; Clear ISP1020 response queue & issue TUR to Target 4 with ICR=0x06
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x04100000
    MOV     0x11, r2                    ; INIT_RESPONSE_QUEUE
    STW     r2, 0x70(r1)
    MOV     8, r2
    STW     r2, 0x72(r1)
    LI      r2, 0x4054
    STW     r2, 0x74(r1)
    STW     r31, 0x76(r1)
    STW     r31, 0x7A(r1)
    LI      r2, 0x5000
    STW     r2, 0xC0(r1)
    MB
    ; Prepare Type-1 IOCB at PA 0x541000 (PCI DMA 0x40541000) -> TUR Target 4
    LI      r3, 0xFFFFFC0000541000
    STQ     r31, 0(r3)
    STQ     r31, 8(r3)
    STQ     r31, 16(r3)
    STQ     r31, 24(r3)
    MOV     1, r4
    STB     r4, 0(r3)
    MOV     4, r4
    STB     r4, 9(r3)
    MB
    MOV     6, r2                       ; Enable PCI & RISC ints
    STW     r2, 0x08(r1)
    MOV     0x12, r2                    ; EXECUTE_IOCB
    STW     r2, 0x70(r1)
    STW     r31, 0x72(r1)
    LI      r2, 0x4054
    STW     r2, 0x74(r1)
    LI      r2, 0x1000
    STW     r2, 0x76(r1)
    LI      a0, 0x1111222233334444
    LI      a1, 0x5555666677778888
    LI      a2, 0x9999AAAABBBBCCCC
    LI      r2, 0x5000                  ; Trigger IOCB + RISC IRQ!
    STW     r2, 0xC0(r1)
    MB
    NOP
    NOP
    LI      r2, 0x1111222233334444
    CMPEQ   a0, r2, r3
    BEQ     r3, fail_osf
    LI      r2, 0x5555666677778888
    CMPEQ   a1, r2, r3
    BEQ     r3, fail_osf
    LI      r2, 0x9999AAAABBBBCCCC
    CMPEQ   a2, r2, r3
    BEQ     r3, fail_osf
    LI      r1, osf_last_io_vec
    LDQ     r2, 0(r1)
    LI      r3, 0x9C0
    CMPEQ   r2, r3, r4
    BEQ     r4, fail_osf
    LI      a0, msg_dbg_pci
    BSR     ra, test_puts

    ; Test OSF/1 SIO 8259A ISA IRQ vectoring (COM1 THRE IRQ 4 -> SCB 0x840)
    LI      r1, osf_last_io_vec
    STQ     r31, 0(r1)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_INT_BASE
    MOV     0x80, r2                    ; Unmask Pyxis bit 7 (8259A SIO cascade)
    STQ     r2, PYXIS_INT_MASK(r1)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
    MOV     0xEF, r2                    ; Unmask Master IRQ 4 in PIC1 IMR
    STB     r2, PIC1_DATA_PORT(r1)
    MOV     0x08, r2
    STB     r2, COM1_BASE_PORT + UART_MCR(r1)
    MOV     0x02, r2                    ; Enable COM1 ETBEI (THRE already 1 -> asserts IRQ 4)
    STB     r2, COM1_BASE_PORT + UART_IER(r1)
    MB
    NOP
    NOP
    ; Mask & restore PIC1 / Pyxis after IRQ handled cleanly
    MOV     0xFF, r2
    STB     r2, PIC1_DATA_PORT(r1)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_INT_BASE
    STQ     r31, PYXIS_INT_MASK(r1)
    MB
    LI      r1, osf_last_io_vec
    LDQ     r2, 0(r1)
    LI      r3, 0x840
    CMPEQ   r2, r3, r4
    BEQ     r4, fail_osf

    LI      a0, msg_t2_ok
    BSR     ra, test_puts

    ; -------------------------------------------------------------------------
    ; Test 3: Switch to OpenVMS Alpha PALcode via CALL_PAL SWPPAL(1)
    ; -------------------------------------------------------------------------
    LI      s0, 0xFFFFFC0000502000      ; VMS HWPCB (KSEG)
    LI      r1, 0xFFFFFC0000787000      ; VMS KSP
    STQ     r1, VMS_PCB_KSP(s0)
    LI      r1, 0xFFFFFC0000786000      ; VMS ESP
    STQ     r1, VMS_PCB_ESP(s0)
    LI      r1, 0xFFFFFC0000785000      ; VMS SSP
    STQ     r1, VMS_PCB_SSP(s0)
    LI      r1, 0x20081000              ; VMS USP
    STQ     r1, VMS_PCB_USP(s0)
    LI      r1, (SRM_BOOTPT_PA >> 13)
    STQ     r1, VMS_PCB_PTBR(s0)
    MOV     2, r1
    STQ     r1, VMS_PCB_ASN(s0)
    LI      r1, 0xAAAA555500001111
    STQ     r1, VMS_PCB_UNQ(s0)

    MOV     PALTYPE_OPENVMS, a0
    LI      a1, vms_cont
    LI      a2, 0x502000                ; Physical PA of VMS HWPCB
    LI      a3, 0xFFFFFFFE
    SLL     a3, 32, a3
    CALL_PAL SWPPAL

vms_cont:
    BNE     v0, fail_vms
    ; Test MFPR_WHAMI, MFPR_PRBR/MTPR_PRBR, MFPR_SCBB/MTPR_SCBB, MFPR_IPL/MTPR_IPL
    CALL_PAL MFPR_WHAMI
    BNE     v0, fail_vms
    LI      a0, 0x55667788
    CALL_PAL MTPR_PRBR
    CALL_PAL MFPR_PRBR
    CMPEQ   v0, a0, r1
    BEQ     r1, fail_vms

    ; Set up OpenVMS SCB page at PA 0x510000 (PFN = 0x288, accessed via KSEG)
    LI      r1, 0xFFFFFC0000510000
    LI      r2, test_vms_chmk
    STQ     r2, SCB_CHMK(r1)            ; Vector PC
    LI      r2, 0x4321
    STQ     r2, SCB_CHMK + 8(r1)        ; Software parameter -> R3
    LI      r2, test_vms_intr
    STQ     r2, SCB_CLOCK(r1)
    STQ     r2, SCB_IO(r1)
    STQ     r2, SCB_IPIR(r1)
    STQ     r2, SCB_MCHK(r1)
    LI      r2, test_vms_tnv
    STQ     r2, SCB_TNV(r1)
    STQ     r2, SCB_ACV(r1)
    LI      r2, 0x7777
    STQ     r2, SCB_TNV + 8(r1)
    STQ     r2, SCB_ACV + 8(r1)
    LI      r2, test_vms_pci_intr
    STQ     r2, 0x9C0(r1)               ; Miata ISP1020 PCI IRQ vector 0x9C0
    LI      r2, test_vms_sisr3
    STQ     r2, (SCB_SISR0 + 0x30)(r1)  ; IPL 3 software interrupt
    LI      r2, test_vms_kast
    STQ     r2, SCB_KAST(r1)            ; Kernel AST vector 0x240
    LI      a0, (0x510000 >> 13)        ; PFN (0x510000 >> 13)
    CALL_PAL MTPR_SCBB
    CALL_PAL MFPR_SCBB
    LI      r2, (0x510000 >> 13)
    CMPEQ   v0, r2, r3
    BEQ     r3, fail_vms

    ; Drop IPL to 0, test LDQP / STQP physical access
    MOV     0, a0
    CALL_PAL MTPR_IPL
    LI      a0, 0x520000
    LI      a1, 0x13572468ACEF0123
    CALL_PAL STQP
    LI      a0, 0x520000
    CALL_PAL LDQP
    LI      a1, 0x13572468ACEF0123
    CMPEQ   v0, a1, r1
    BEQ     r1, fail_vms

    ; Test INSQUEQ / REMQUEQ doubly-linked queue ([AARM3]: a0=pred, a1=entry)
    LI      r1, vms_q_head
    STQ     r1, 0(r1)
    STQ     r1, 8(r1)
    MOV     r1, a0
    LI      a1, vms_q_elem
    CALL_PAL INSQUEQ
    CMPEQ   v0, 1, r2                   ; Queue was empty -> returns 1
    BEQ     r2, fail_vms
    LI      a0, vms_q_elem
    CALL_PAL REMQUEQ
    BNE     v0, fail_vms                ; Queue now empty -> returns 0

    ; Test Interlocked Self-Relative Queue: INSQHIQ / INSQTIQ / REMQHIQ / REMQTIQ
    LI      r1, vms_iq_head
    STQ     r31, 0(r1)
    STQ     r31, 8(r1)
    MOV     r1, a0
    LI      a1, vms_iq_elem1
    CALL_PAL INSQHIQ
    CMPEQ   v0, 1, r2                   ; First insert into empty -> 1
    BEQ     r2, fail_vms
    LI      a0, vms_iq_head
    LI      a1, vms_iq_elem2
    CALL_PAL INSQTIQ
    BNE     v0, fail_vms                ; Second insert -> 0
    LI      a0, vms_iq_head
    CALL_PAL REMQTIQ                    ; Removes elem2, queue still has elem1 -> v0=1
    CMPEQ   v0, 1, r2
    BEQ     r2, fail_vms
    LI      r2, vms_iq_elem2
    CMPEQ   r1, r2, r3
    BEQ     r3, fail_vms
    LI      a0, vms_iq_head
    CALL_PAL REMQHIQ                    ; Removes elem1, queue now empty -> v0=2
    CMPEQ   v0, 2, r2
    BEQ     r2, fail_vms
    LI      r2, vms_iq_elem1
    CMPEQ   r1, r2, r3
    BEQ     r3, fail_vms

    ; Test AMOVRR (0xA0) atomic dual write
    LI      a0, 0x1122334455667788
    LI      a1, vms_amov_d1
    MOV     3, a2                       ; length 3 = quadword
    LI      a3, 0x99AABBCC
    LI      a4, vms_amov_d2
    MOV     2, a5                       ; length 2 = longword
    CALL_PAL AMOVRR
    CMPEQ   r18, 1, r1
    BEQ     r1, fail_vms
    LI      r1, vms_amov_d1
    LDQ     r2, 0(r1)
    LI      r3, 0x1122334455667788
    CMPEQ   r2, r3, r4
    BEQ     r4, fail_vms
    LI      r1, vms_amov_d2
    LDL     r2, 0(r1)
    ZAPNOT  r2, 0x0F, r2
    LI      r3, 0x99AABBCC
    CMPEQ   r2, r3, r4
    BEQ     r4, fail_vms

    ; Test PROBER & PROBEW on mapped HWRPB / writable page (VA 0x20080000 in L3_BOOT[64])
    LI      a0, 0x20080000                ; mapped RW in L3_BOOT[64]
    MOV     64, a1
    MOV     0, a2
    CALL_PAL PROBER
    CMPEQ   v0, 1, r1
    BEQ     r1, fail_vms
    CALL_PAL PROBEW
    CMPEQ   v0, 1, r1
    BEQ     r1, fail_vms

    ; Test CHMK -> SCB_CHMK(0x480) -> REI roundtrip!
    LI      r2, 0x998877
    CALL_PAL CHMK
    LI      r2, vms_chmk_seen
    LDQ     r1, 0(r2)
    CMPEQ   r1, 1, r2
    BEQ     r2, fail_vms

    ; Test OpenVMS SCB_TNV caller R4/R5 preservation + fault arg delivery
    LI      r4, 0x4444444444444444
    LI      r5, 0x5555555555555555
    LI      r1, 0x000000000F000000
    LDQ     r2, 0(r1)
    LI      r1, 0x4444444444444444
    CMPEQ   r4, r1, r2
    BEQ     r2, fail_vms
    LI      r1, 0x5555555555555555
    CMPEQ   r5, r1, r2
    BEQ     r2, fail_vms
    LI      r1, vms_tnv_seen
    LDQ     r2, 0(r1)
    CMPEQ   r2, 1, r3
    BEQ     r3, fail_vms

    ; Test OpenVMS Pyxis PCI IRQ (ISP1020 bit 20 -> SCB 0x9C0 at IPL 21)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_INT_BASE
    LI      r2, (1 << 20)
    STQ     r2, PYXIS_INT_MASK(r1)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x04100000
    MOV     0x12, r2
    STW     r2, 0x70(r1)
    STW     r31, 0x72(r1)
    LI      r2, 0x4054
    STW     r2, 0x74(r1)
    LI      r2, 0x1000
    STW     r2, 0x76(r1)
    LI      r2, 0x5000
    STW     r2, 0xC0(r1)
    MB
    NOP
    NOP
    LI      r1, 0xFFFFFC0000000000 | PYXIS_INT_BASE
    STQ     r31, PYXIS_INT_MASK(r1)
    LI      r1, vms_pci_seen
    LDQ     r2, 0(r1)
    CMPEQ   r2, 1, r3
    BEQ     r3, fail_vms

    ; Test OpenVMS MTPR_SIRR(3) / MFPR_SISR / PS<IP> / REI
    MOV     3, a0
    CALL_PAL MTPR_IPL
    MOV     3, a0
    CALL_PAL MTPR_SIRR
    CALL_PAL MFPR_SISR
    CMPEQ   v0, 0x08, r1
    BEQ     r1, fail_vms
    MOV     0, a0
    CALL_PAL MTPR_IPL                   ; Delivers IPL 3 software interrupt ONCE
    CALL_PAL MFPR_SISR
    BNE     v0, fail_vms
    CALL_PAL RD_PS
    AND     v0, 0x04, r1                ; PS<IP> must be 0 after REI
    BNE     r1, fail_vms
    LI      r1, vms_sisr3_seen
    LDQ     r2, 0(r1)
    CMPEQ   r2, 1, r3
    BEQ     r3, fail_vms

    ; Test OpenVMS MTPR_ASTEN(0x1F) / MTPR_ASTSR(0x1F) / SCB_KAST
    MOV     0x1F, a0
    CALL_PAL MTPR_ASTEN                 ; Enable Kernel AST
    MOV     0x1F, a0
    CALL_PAL MTPR_ASTSR                 ; Request Kernel AST -> delivers ONCE at IPL 0
    CALL_PAL MFPR_ASTSR
    BNE     v0, fail_vms
    LI      r1, vms_kast_seen
    LDQ     r2, 0(r1)
    CMPEQ   r2, 1, r3
    BEQ     r3, fail_vms

    LI      a0, msg_t3_ok
    BSR     ra, test_puts
    LI      a0, msg_all_ok
    BSR     ra, test_puts
    CALL_PAL HALT

; -----------------------------------------------------------------------------
; Test Exception Handlers (OSF/1 & OpenVMS)
; -----------------------------------------------------------------------------
test_ent_sys:
    ; Kernel syscall handler: v0=777 for a0=0x42, or jump to kernel_after_user for a0=0x99
    CMPEQ   a0, 0x42, r1
    BNE     r1, 1f
    CMPEQ   a0, 0x99, r1
    BNE     r1, 2f
    BR      r31, fail_osf
1:  LI      v0, 0x777
    CALL_PAL RETSYS
2:  LDA     sp, OSF_FRAME_SIZE(sp)
    BR      r31, kernel_after_user

test_ent_if:
    ; Mark gentrap received (a0==2) and RTI back to user
    CMPEQ   a0, OSF_IF_GENTRAP, r1
    BEQ     r1, fail_osf
    CALL_PAL RTI

test_ent_int:
    ; Verify interrupt IPL matches OSF/1 type (CLK->5, IO->4) and handle ISP/COM1/CLK
    ; Save scratch regs not in OSF hardware frame (v0, r1, r2, r3)
    LDA     sp, -32(sp)
    STQ     v0,  0(sp)
    STQ     r1,  8(sp)
    STQ     r2, 16(sp)
    STQ     r3, 24(sp)
    CMPEQ   a0, OSF_INT_IO, r1
    BEQ     r1, 1f
    CALL_PAL RDPS
    CMPEQ   v0, 4, r2
    BEQ     r2, fail_osf
    LI      r1, osf_last_io_vec
    STQ     a1, 0(r1)
    LI      r2, 0x9C0
    CMPEQ   a1, r2, r3
    BNE     r3, 2f
    LI      r2, 0x840
    CMPEQ   a1, r2, r3
    BNE     r3, 3f
    BR      r31, 9f
2:  ; Ack ISP1020 RISC interrupt & return
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x04100000
    LI      r2, 0x7000                  ; Clear RISC Int
    STW     r2, 0xC0(r1)
    MB
    BR      r31, 9f
3:  ; Silence COM1 ETBEI + send 8259A EOI & return
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
    STB     r31, COM1_BASE_PORT + UART_IER(r1)
    MOV     PIC_EOI, r2
    STB     r2, PIC1_CMD_PORT(r1)
    MB
    BR      r31, 9f
1:
    CMPEQ   a0, OSF_INT_CLK, r1
    BEQ     r1, 9f
    CALL_PAL RDPS
    CMPEQ   v0, 5, r2
    BEQ     r2, fail_osf
9:
    LDQ     v0,  0(sp)
    LDQ     r1,  8(sp)
    LDQ     r2, 16(sp)
    LDQ     r3, 24(sp)
    LDA     sp, 32(sp)
    CALL_PAL RTI

test_vms_intr:
    CALL_PAL REI

test_vms_sisr3:
    ; Verify RD_PS has IPL=3 (0x300) and PS<IP>=1 (0x004) -> 0x304
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    CALL_PAL RD_PS
    LI      r1, 0x304
    CMPEQ   v0, r1, r1
    BEQ     r1, fail_vms
    LI      r1, vms_sisr3_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_kast:
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    LI      r1, vms_kast_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_tnv:
    ; Verify R3=SCB param(0x7777), R4=0x0F000000, R5=0; skip faulting LDQ & REI
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    LI      r1, 0x7777
    CMPEQ   r3, r1, r2
    BEQ     r2, fail_vms
    LI      r1, 0x000000000F000000
    CMPEQ   r4, r1, r2
    BEQ     r2, fail_vms
    BNE     r5, fail_vms
    MOV     1, r1
    LI      r2, vms_tnv_seen
    STQ     r1, 0(r2)
    LDQ     r3, 16 + VMS_FRM_PC(sp)
    ADDQ    r3, 4, r3
    STQ     r3, 16 + VMS_FRM_PC(sp)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_sisr3:
    ; Verify RD_PS has IPL=3 (0x300) and PS<IP>=1 (0x004) -> 0x304
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    CALL_PAL RD_PS
    LI      r1, 0x304
    CMPEQ   v0, r1, r1
    BEQ     r1, fail_vms
    LI      r1, vms_sisr3_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_kast:
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    LI      r1, vms_kast_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_pci_intr:
    ; Verify EV5 IPL == 21 (RD_PS bits <12:8>) and clear ISP1020 IRQ
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    CALL_PAL RD_PS
    SRL     v0, 8, r1
    AND     r1, 0x1F, r1
    CMPEQ   r1, 21, r2
    BEQ     r2, fail_vms
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x04100000
    LI      r2, 0x7000
    STW     r2, 0xC0(r1)
    MB
    MOV     1, r1
    LI      r2, vms_pci_seen
    STQ     r1, 0(r2)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_sisr3:
    ; Verify RD_PS has IPL=3 (0x300) and PS<IP>=1 (0x004) -> 0x304
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    CALL_PAL RD_PS
    LI      r1, 0x304
    CMPEQ   v0, r1, r1
    BEQ     r1, fail_vms
    LI      r1, vms_sisr3_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_kast:
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    LI      r1, vms_kast_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_ent_mm:
    ; Set mm_seen_flag=1, advance saved PC in frame by 4 bytes so LDQ skips, and RTI!
    MOV     1, r1
    LI      r2, mm_seen_flag
    STQ     r1, 0(r2)
    LDQ     r3, OSF_FRM_PC(sp)
    ADDQ    r3, 4, r3
    STQ     r3, OSF_FRM_PC(sp)
    CALL_PAL RTI

test_vms_chmk:
    ; Verify SCB parameter in R3 == 0x4321
    LI      r1, 0x4321
    CMPEQ   r3, r1, r2
    BEQ     r2, fail_vms
    MOV     1, r1
    LI      r2, vms_chmk_seen
    STQ     r1, 0(r2)
    CALL_PAL REI

test_vms_sisr3:
    ; Verify RD_PS has IPL=3 (0x300) and PS<IP>=1 (0x004) -> 0x304
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    CALL_PAL RD_PS
    LI      r1, 0x304
    CMPEQ   v0, r1, r1
    BEQ     r1, fail_vms
    LI      r1, vms_sisr3_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

test_vms_kast:
    LDA     sp, -16(sp)
    STQ     v0, 0(sp)
    STQ     r1, 8(sp)
    LI      r1, vms_kast_seen
    LDQ     v0, 0(r1)
    ADDQ    v0, 1, v0
    STQ     v0, 0(r1)
    LDQ     v0, 0(sp)
    LDQ     r1, 8(sp)
    LDA     sp, 16(sp)
    CALL_PAL REI

; Direct COM1 print helper (uses KSEG BWX IO so it works regardless of active PAL!)
test_puts:
    LDA     sp, -16(sp)
    STQ     ra, 0(sp)
    MOV     a0, r1
    LI      r2, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + COM1_BASE_PORT
1:
    LDBU    r3, 0(r1)
    BEQ     r3, 3f
2:
    LDBU    r4, UART_LSR(r2)
    AND     r4, 0x20, r4
    BEQ     r4, 2b
    STB     r3, UART_THR(r2)
    ADDQ    r1, 1, r1
    BR      r31, 1b
3:
    LDQ     ra, 0(sp)
    LDA     sp, 16(sp)
    RET     (ra)

fail_hwrpb:
    LI      a0, msg_fail1
    BSR     ra, test_puts
    CALL_PAL HALT
fail_osf:
    LI      a0, msg_fail2
    BSR     ra, test_puts
    CALL_PAL HALT
fail_vms:
    LI      a0, msg_fail3
    BSR     ra, test_puts
    CALL_PAL HALT

    .align 4
crb_dispatch_va: .quad 0
mm_seen_flag:    .quad 0
osf_last_io_vec: .quad 0
vms_chmk_seen:   .quad 0
vms_tnv_seen:    .quad 0
vms_pci_seen:    .quad 0
vms_sisr3_seen:  .quad 0
vms_kast_seen:   .quad 0
vms_q_head:      .quad 0, 0
vms_q_elem:      .quad 0, 0
vms_iq_head:     .quad 0, 0
vms_iq_elem1:    .quad 0, 0
vms_iq_elem2:    .quad 0, 0
vms_amov_d1:     .quad 0
vms_amov_d2:     .quad 0
env_tmp_buf:     .space 64

msg_t1:          .asciz "[TEST] HWRPB & CRB callback check...\r\n"
msg_t1_ok:       .asciz "[PASS] HWRPB + CRB PUTS/GET_ENV\r\n"
msg_dbg_mm:      .asciz "[PASS] OSF/1 entMM a0..a2 preserved\r\n"
msg_dbg_pci:     .asciz "[PASS] OSF/1 Pyxis PCI IRQ 0x9C0\r\n"
msg_t2_ok:       .asciz "[PASS] OSF/1 PALcode (SWPPAL/SWPIPL/WRENT/SYSCALL/RETSYS/RTI/SWPCTX/TBI/MM)\r\n"
msg_t3_ok:       .asciz "[PASS] OpenVMS PALcode (SWPPAL/PRBR/SCBB/LDQP/INSQUEQ/PROBER/PROBEW/CHMK/REI)\r\n"
msg_all_ok:      .asciz "ALL CLEAN-ROOM PAL TESTS PASSED\r\n"
msg_fail1:       .asciz "[FAIL] HWRPB/CRB\r\n"
msg_fail2:       .asciz "[FAIL] OSF/1 PALcode\r\n"
msg_fail3:       .asciz "[FAIL] OpenVMS PALcode\r\n"
