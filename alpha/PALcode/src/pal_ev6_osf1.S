; /*
;  * pal_ev6_osf1.S - Clean-room Alpha 21264 (EV6) OSF/1 (Tru64/Linux/BSD) PALcode
;  *
;  * Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
;  * SPDX-License-Identifier: BSD-3-Clause
;  *
;  * Clean-room implementation based on:
;  * - Alpha Architecture Reference Manual, 3rd Ed. (EC-QD2KC-TE), Part II (OSF/1)
;  * - Alpha 21264/EV67 Hardware Reference Manual (DS-0027B-TE), Ch. 2 & 5
;  */

        .include "../include/alpha_pal_arch.inc"
        .include "../include/ev6_ipr.inc"

        .equ    PAL_SCRATCH_OFF,    0x1000
        .equ    SCR_ENT_INT,        0x00
        .equ    SCR_ENT_ARITH,      0x08
        .equ    SCR_ENT_MM,         0x10
        .equ    SCR_ENT_IF,         0x18
        .equ    SCR_ENT_UNA,        0x20    ; /* OSF_WRENT_UNA = 4 */
        .equ    SCR_ENT_SYS,        0x28    ; /* OSF_WRENT_SYS = 5 */
        .equ    SCR_SYSVAL,         0x30
        .equ    SCR_UNIQUE,         0x38
        .equ    SCR_MCES,           0x40
        .equ    SCR_WHAMI,          0x48
        .equ    SCR_IPL,            0x50
        .equ    SCR_TMP0,           0x58
        .equ    SCR_TMP1,           0x60
        .equ    SCR_TMP2,           0x68
        .equ    SCR_TMP3,           0x70
        .equ    SCR_NEW_A0,         0x78
        .equ    SCR_NEW_A1,         0x80
        .equ    SCR_NEW_A2,         0x88
        .equ    SCR_VIRBND,         0x90
        .equ    SCR_SYSPTBR,        0x98

        ; /* PCB offsets (OSF/1) */
        .equ    PCB_KSP,            0x00
        .equ    PCB_USP,            0x08
        .equ    PCB_PTBR,           0x10
        .equ    PCB_PCC,            0x18
        .equ    PCB_ASN,            0x1C
        .equ    PCB_UNIQUE,         0x20
        .equ    PCB_FLAGS,          0x28

        .text
        .org    0x0000

; /* ======================================================================
;  * Hardware Entry Vectors (0x0000 .. 0x0600)
;  * ====================================================================== */

        .org    PALO_RESET
ev6_reset:
        br      $31, ev6_reset_cont

        .org    PALO_IACV
ev6_iacv:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $6, EV6_ITB_IS          ; /* invalidate stale ITB entry */
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $6, SCR_NEW_A0($4)
        hw_mfpr $5, EV6_MM_STAT
        and     $5, 8, $5               ; /* bit 3 = FOE */
        lda     $7, 1($31)              ; /* default ACV */
        beq     $5, 1f
        lda     $7, 3($31)              ; /* FOE */
1:      hw_st/pq $7, SCR_NEW_A1($4)
        lda     $7, -1($31)
        hw_st/pq $7, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_MM($4)
        br      $31, ev6_deliver_kern

        .org    PALO_INTR
ev6_intr:
        br      $31, ev6_intr_cont

        .org    PALO_ITBM
ev6_itbm:
        br      $31, ev6_itbm_cont

        .org    PALO_DTBM_S
ev6_dtbm_s:
        br      $31, ev6_dtbm_s_cont

        .org    PALO_DTBM_D3
ev6_dtbm_d3:
        br      $31, ev6_dtbm_tnv

        .org    PALO_DTBM_D4
ev6_dtbm_d4:
        br      $31, ev6_dtbm_tnv

        .org    PALO_ALGN
ev6_algn:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_mfpr $5, EV6_VA
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_mfpr $5, EV6_MM_STAT
        srl     $5, 11, $7
        and     $7, 0x3F, $7            ; /* a1 = opcode */
        hw_st/pq $7, SCR_NEW_A1($4)
        srl     $5, 6, $7
        and     $7, 0x1F, $7            ; /* a2 = Ra */
        hw_st/pq $7, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_UNA($4)
        br      $31, ev6_deliver_kern

        .org    PALO_DFLT
ev6_dflt:
        br      $31, ev6_dflt_cont

        .org    PALO_MCHK
ev6_mchk:
        call_pal 0x00

        .org    PALO_RSVI
ev6_rsvi:
        hw_mfpr $6, EV6_EXC_ADDR
        bic     $6, 3, $6
        addq    $6, 4, $6               ; /* [AARM3] Part II-B Sec. 3.3: entIF(OPCDEC) pushes PC+4 */
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        lda     $5, 4($31)              ; /* OSF_IF_OPCDEC = 4 */
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_IF($4)
        br      $31, ev6_deliver_kern

        .org    PALO_TRAP
ev6_trap:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_mfpr $5, EV6_EXC_SUM
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_mfpr $5, EV6_EXC_MASK
        hw_st/pq $5, SCR_NEW_A1($4)
        hw_mtpr $31, EV6_EXC_SUM
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_ARITH($4)
        br      $31, ev6_deliver_kern

        .org    PALO_FDIS
ev6_fdis:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        lda     $5, 3($31)              ; /* fen */
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_IF($4)
        br      $31, ev6_deliver_kern

; /* ======================================================================
;  * Common PAL helpers (0x0640 .. 0x0FFF)
;  * ====================================================================== */

ev6_reset_cont:
        hw_mfpr $4, EV6_PAL_BASE
        lda     $5, PAL_SCRATCH_OFF($4)
        hw_st/pq $31, SCR_ENT_INT($5)
        hw_st/pq $31, SCR_ENT_ARITH($5)
        hw_st/pq $31, SCR_ENT_MM($5)
        hw_st/pq $31, SCR_ENT_IF($5)
        hw_st/pq $31, SCR_ENT_SYS($5)
        hw_st/pq $31, SCR_ENT_UNA($5)
        hw_st/pq $31, SCR_SYSVAL($5)
        hw_st/pq $31, SCR_UNIQUE($5)
        hw_st/pq $31, SCR_MCES($5)
        hw_st/pq $31, SCR_WHAMI($5)
        lda     $4, 7($31)
        hw_st/pq $4, SCR_IPL($5)
        hw_ret_stall ($26)

; /* Apply IPL in $4 (0..7) to EV6_IER; clobbers $4, $5; returns via $20 */
ev6_apply_ipl:
        and     $4, 7, $4
        hw_mfpr $5, EV6_PAL_BASE
        lda     $5, PAL_SCRATCH_OFF($5)
        hw_st/pq $4, SCR_IPL($5)
        cmplt   $4, 3, $5
        bne     $5, 1f                  ; /* IPL 0..2: enable all */
        cmplt   $4, 5, $5
        bne     $5, 2f                  ; /* IPL 3..4: clock only */
        hw_mtpr $31, EV6_IER            ; /* IPL 5..7: mask all */
        ret     $31, ($20), 1
1:      lda     $5, -1($31)
        sll     $5, 14, $5
        hw_mtpr $5, EV6_IER
        ret     $31, ($20), 1
2:      lda     $5, 1($31)
        sll     $5, 31, $5
        hw_mtpr $5, EV6_IER
        ret     $31, ($20), 1

ev6_intr_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_ISUM
        srl     $4, 31, $5
        blbs    $5, ev6_intr_clk        ; /* bit 31 = RTC/Clock */
        srl     $4, 29, $5
        blbs    $5, ev6_intr_dev        ; /* bit 29 = Tsunami Cchip Device */
        hw_ret  ($6)

ev6_intr_clk:
        lda     $4, 1($31)
        sll     $4, 31, $4
        hw_mtpr $4, EV6_HW_INT_CLR      ; /* clear RTC interrupt latch */
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        lda     $5, 1($31)              ; /* a0 = 1 (clock) */
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_INT($4)
        lda     $7, 5($31)              ; /* new IPL = 5 */
        br      $31, ev6_deliver_intr

ev6_intr_dev:
        ; /* Read physical Tsunami DIR0 at 0x801A0000280 */
        lda     $4, 0x0801($31)
        sll     $4, 32, $4
        lda     $5, 0xA0($31)
        sll     $5, 24, $5
        bis     $4, $5, $4
        hw_ld/pq $4, 0x280($4)          ; /* DIR0 */
        beq     $4, ev6_intr_none
        ; /* Check bit 55 (ISA PIC cascade) */
        srl     $4, 55, $5
        blbs    $5, ev6_intr_isa
        ; /* Find lowest set bit b in DIR0[47:0] */
        lda     $5, 0($31)
1:      blbs    $4, 2f
        srl     $4, 1, $4
        addq    $5, 1, $5
        cmplt   $5, 48, $7
        bne     $7, 1b
        br      $31, ev6_intr_none
2:      addq    $5, 16, $5              ; /* Linux IRQ = 16 + b */
        sll     $5, 4, $5
        lda     $5, 0x800($5)           ; /* a1 = 0x800 + (irq << 4) */
        br      $31, ev6_intr_dev_go
ev6_intr_isa:
        ; /* Read PCI0 IACK at 0x801F8000000 */
        lda     $4, 0x0801($31)
        sll     $4, 32, $4
        lda     $5, 0xF8($31)
        sll     $5, 24, $5
        bis     $4, $5, $4
        hw_ld/pl $5, 0($4)
        and     $5, 0x0F, $5
        sll     $5, 4, $5
        lda     $5, 0x800($5)           ; /* a1 = 0x800 + (isa_irq << 4) */
ev6_intr_dev_go:
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $5, SCR_NEW_A1($4)
        lda     $5, 3($31)              ; /* a0 = 3 (device) */
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_INT($4)
        lda     $7, 4($31)              ; /* new IPL = 4 */
        br      $31, ev6_deliver_intr
ev6_intr_none:
        hw_ret  ($6)

ev6_itbm_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ld/pq $5, PCB_PTBR($23)
        sll     $5, 13, $5
        srl     $6, 33, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, ev6_itbm_tnv
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $6, 23, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, ev6_itbm_tnv
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $6, 13, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, ev6_itbm_tnv
        and     $5, 8, $7               ; /* check PTE_FOE (bit 3) */
        bne     $7, ev6_itbm_foe
        ; /* OS QUIRK (Digital UNIX / Tru64): mirror ERE (bit 9) -> URE (bit 11)
        ;  * so EV6 user mode accepts both OSF/1 and Linux/BSD PTE conventions. */
        lda     $7, 0x200($31)
        and     $5, $7, $7
        sll     $7, 2, $7
        bis     $5, $7, $5
        hw_mtpr $6, EV6_ITB_TAG
        hw_mtpr $5, EV6_ITB_PTE
        hw_ret_stall ($6)
ev6_itbm_foe:
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $6, SCR_NEW_A0($4)
        lda     $5, 3($31)              ; /* FOE */
        hw_st/pq $5, SCR_NEW_A1($4)
        lda     $5, -1($31)
        hw_st/pq $5, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_MM($4)
        br      $31, ev6_deliver_kern
ev6_itbm_tnv:
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $6, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        lda     $5, -1($31)
        hw_st/pq $5, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_MM($4)
        br      $31, ev6_deliver_kern

ev6_dtbm_s_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_VA
        hw_ld/pq $5, PCB_PTBR($23)
        sll     $5, 13, $5
        srl     $4, 33, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, ev6_dtbm_tnv
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $4, 23, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, ev6_dtbm_tnv
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $4, 13, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, ev6_dtbm_tnv
        ; /* OS QUIRK (Digital UNIX / Tru64): mirror ERE/EWE (bits 9,13) -> URE/UWE (bits 11,15). */
        lda     $7, 0x2200($31)
        and     $5, $7, $7
        sll     $7, 2, $7
        bis     $5, $7, $5
        hw_mtpr $4, EV6_DTB_TAG0
        hw_mtpr $5, EV6_DTB_PTE0
        hw_ret_stall ($6)
ev6_dtbm_tnv:
        hw_mfpr $6, EV6_EXC_ADDR
        blbs    $6, ev6_halt_spin       ; /* nested PALmode TNV = unmapped kernel stack */
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_mfpr $5, EV6_VA
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        hw_mfpr $5, EV6_MM_STAT
        and     $5, 1, $5               ; /* 0=read, 1=write */
        hw_st/pq $5, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_MM($4)
        br      $31, ev6_deliver_kern

ev6_dflt_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_mfpr $5, EV6_VA
        hw_mtpr $5, EV6_ITB_IS
        hw_mtpr $5, EV6_DTB_IS0
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_mfpr $5, EV6_MM_STAT
        and     $5, 1, $7               ; /* a2 = 0=read, 1=write */
        hw_st/pq $7, SCR_NEW_A2($4)
        and     $5, 2, $7
        bne     $7, 1f                  ; /* ACV */
        and     $5, 4, $7
        bne     $7, 2f                  ; /* FOR */
        and     $5, 8, $7
        bne     $7, 3f                  ; /* FOW */
        lda     $7, 0($31)              ; /* TNV */
        br      $31, 4f
1:      lda     $7, 1($31)              ; /* ACV */
        br      $31, 4f
2:      lda     $7, 2($31)              ; /* FOR */
        br      $31, 4f
3:      lda     $7, 4($31)              ; /* FOW */
4:      hw_st/pq $7, SCR_NEW_A1($4)
        hw_ld/pq $5, SCR_ENT_MM($4)
        br      $31, ev6_deliver_kern

pal_tbi_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        addq    $16, 2, $4
        beq     $4, pal_tbi_ia
        addq    $16, 1, $4
        beq     $4, pal_tbi_iap
        cmpeq   $16, 1, $4
        bne     $4, pal_tbi_isi
        cmpeq   $16, 2, $4
        bne     $4, pal_tbi_isd
        cmpeq   $16, 3, $4
        bne     $4, pal_tbi_isb
        hw_ret  ($6)
pal_tbi_ia:
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        hw_ret_stall ($6)
pal_tbi_iap:
        hw_mtpr $31, EV6_ITB_IAP
        hw_mtpr $31, EV6_DTB_IAP
        hw_ret_stall ($6)
pal_tbi_isi:
        hw_mtpr $17, EV6_ITB_IS
        hw_ret_stall ($6)
pal_tbi_isd:
        hw_mtpr $17, EV6_DTB_IS0
        hw_ret_stall ($6)
pal_tbi_isb:
        hw_mtpr $17, EV6_ITB_IS
        hw_mtpr $17, EV6_DTB_IS0
        hw_ret_stall ($6)

; /* Deliver exception to kernel handler in $5, return PC in $6 */
ev6_deliver_kern:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, PAL_SCRATCH_OFF($7)
        hw_ld/pq $7, SCR_IPL($7)        ; /* keep current IPL unchanged */
        ; /* fall through to ev6_deliver_intr */

; /* Deliver interrupt/exception: $5=handler, $6=ret PC, $7=new IPL */
ev6_deliver_intr:
        beq     $5, ev6_halt_spin
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $5, SCR_TMP1($4)       ; /* save handler */
        hw_st/pq $6, SCR_TMP2($4)       ; /* save ret PC */
        hw_st/pq $7, SCR_TMP3($4)       ; /* save new IPL */
        hw_ld/pq $7, SCR_IPL($4)
        and     $7, 7, $7               ; /* old ps = old IPL */
        hw_mfpr $5, EV6_CM
        hw_mtpr $31, EV6_CM             ; /* kernel mode before stack ops */
        beq     $5, 1f
        hw_st/pq $30, PCB_USP($23)
        hw_ld/pq $30, PCB_KSP($23)
        bis     $7, 8, $7               ; /* ps.mode = user (8) */
1:      hw_st/pq $7, SCR_TMP0($4)       ; /* save old ps */
        hw_ld/pq $4, SCR_TMP3($4)       ; /* desired new IPL */
        bsr     $20, ev6_apply_ipl
        lda     $30, -48($30)
        hw_ld/vq $7, 0($30)             ; /* pre-touch stack frame (DTBM-safe) */
        hw_ld/vq $7, 40($30)
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, PAL_SCRATCH_OFF($7)
        hw_ld/pq $4, SCR_TMP0($7)       ; /* old ps */
        hw_ld/pq $5, SCR_TMP1($7)       ; /* handler */
        hw_ld/pq $6, SCR_TMP2($7)       ; /* ret PC */
        hw_st/vq $4, 0($30)
        hw_st/vq $6, 8($30)
        hw_st/vq $29, 16($30)
        hw_st/vq $16, 24($30)
        hw_st/vq $17, 32($30)
        hw_st/vq $18, 40($30)
        hw_ld/pq $16, SCR_NEW_A0($7)
        hw_ld/pq $17, SCR_NEW_A1($7)
        hw_ld/pq $18, SCR_NEW_A2($7)
        lda     $29, 0($22)             ; /* gp = KGP */
        bic     $5, 3, $5               ; /* prevent PALmode escape on odd handler VA */
        hw_ret  ($5)

ev6_halt_spin:
        call_pal 0x00
        br      $31, ev6_halt_spin

pal_rti_cont:
        hw_ld/vq $7, 0($30)             ; /* pre-touch stack frame (DTBM-safe) */
        hw_ld/vq $7, 40($30)
        hw_ld/vq $4, 0($30)             ; /* ps */
        hw_ld/vq $6, 8($30)             ; /* pc */
        hw_ld/vq $29, 16($30)           ; /* gp */
        hw_ld/vq $16, 24($30)
        hw_ld/vq $17, 32($30)
        hw_ld/vq $18, 40($30)
        lda     $30, 48($30)
        bic     $6, 3, $6               ; /* ensure non-PAL return PC */
        lda     $7, 0($4)               ; /* save ps in $7 (apply_ipl clobbers $4,$5) */
        and     $7, 8, $5
        beq     $5, 1f
        lda     $4, 0($31)              ; /* User mode always runs at IPL 0 */
        bsr     $20, ev6_apply_ipl
        hw_st/pq $30, PCB_KSP($23)
        hw_ld/pq $30, PCB_USP($23)
        lda     $4, 24($31)             ; /* CM = user (3 << 3) */
        hw_mtpr $4, EV6_CM
        hw_ret  ($6)
1:      bsr     $20, ev6_apply_ipl      ; /* Kernel mode: sets IPL = ps & 7 */
        hw_mtpr $31, EV6_CM
        hw_ret  ($6)

pal_wrfen_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_I_CTL
        lda     $5, -5($31)
        and     $4, $5, $4
        and     $16, 1, $5
        sll     $5, 2, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_I_CTL
        and     $16, 1, $5
        hw_ld/pq $4, PCB_FLAGS($23)
        lda     $7, -2($31)
        and     $4, $7, $4
        bis     $4, $5, $4
        hw_st/pq $4, PCB_FLAGS($23)
        hw_mfpr $4, EV6_PCTX
        lda     $7, -5($31)
        and     $4, $7, $4
        sll     $5, 2, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_ret_stall ($6)

pal_swpctx_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($23)
        hw_st/pq $30, PCB_KSP($23)
        rpcc    $4
        srl     $4, 32, $5
        addl    $4, $5, $4
        hw_st/pl $4, PCB_PCC($23)       ; /* 32-bit PCC store (do not clobber ASN) */
        hw_ld/pq $7, PCB_PTBR($23)      ; /* old PTBR */
        lda     $23, 0($16)
        hw_ld/pq $30, PCB_KSP($23)
        hw_ld/pl $4, PCB_PCC($23)
        rpcc    $5
        subl    $4, $5, $4
        sll     $4, 32, $4
        hw_mtpr $4, EV6_CC
        hw_ld/pl $4, PCB_ASN($23)
        and     $4, 0xFF, $4
        sll     $4, 39, $5
        hw_ld/pq $20, PCB_FLAGS($23)
        and     $20, 1, $20
        sll     $20, 2, $20             ; /* FEN in bit 2 */
        bis     $5, $20, $5
        hw_mtpr $5, EV6_PCTX
        hw_ld/pq $5, PCB_PTBR($23)      ; /* new PTBR */
        cmpeq   $5, $7, $5
        beq     $5, 1f                  ; /* PTBR changed -> flush process TLBs */
        bne     $4, 2f                  ; /* ASN == 0 -> flush process TLBs */
1:      hw_mtpr $31, EV6_ITB_IAP
        hw_mtpr $31, EV6_DTB_IAP
2:      hw_mfpr $5, EV6_I_CTL
        lda     $7, -5($31)             ; /* ~4 (preserve shadow $22 = KGP!) */
        and     $5, $7, $5
        bis     $5, $20, $5
        hw_mtpr $5, EV6_I_CTL
        hw_ret_stall ($6)

pal_swppal_cont:
        cmpeq   $16, 1, $4
        bne     $4, pal_swppal_vms
        lda     $23, 0($18)             ; /* a2 = PCBB */
        lda     $21, 0($19)             ; /* a3 = VPTPTR */
        hw_ld/pq $30, PCB_KSP($23)
        hw_ld/pl $4, PCB_ASN($23)
        and     $4, 0xFF, $4
        sll     $4, 39, $4
        hw_ld/pq $5, PCB_FLAGS($23)
        and     $5, 1, $5
        sll     $5, 2, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_mtpr $31, EV6_CM
        lda     $4, 7($31)
        bsr     $20, ev6_apply_ipl
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        lda     $0, 0($31)
        bic     $17, 3, $17             ; /* ensure non-PAL target PC */
        hw_ret_stall ($17)

pal_swppal_vms:
        ; /* Switch EV6_PAL_BASE to 0x28000 (OpenVMS EV6 PALcode) */
        lda     $4, 0x28($31)
        sll     $4, 12, $4              ; /* 0x28000 */
        hw_mtpr $4, EV6_PAL_BASE
        lda     $7, 0x1000($4)          ; /* 0x29000 = VMS scratch */
        hw_st/pq $18, 0x10($7)          ; /* VMS_SCR_PCBB */
        hw_st/pq $19, 0x60($7)          ; /* VMS_SCR_VPTB */
        hw_ld/pq $30, 0x00($18)         ; /* VMS_PCB_KSP */
        hw_st/pq $30, 0x20($7)          ; /* VMS_SCR_KSP */
        hw_ld/pq $5, 0x08($18)          ; /* VMS_PCB_ESP */
        hw_st/pq $5, 0x28($7)
        hw_ld/pq $5, 0x10($18)          ; /* VMS_PCB_SSP */
        hw_st/pq $5, 0x30($7)
        hw_ld/pq $5, 0x18($18)          ; /* VMS_PCB_USP */
        hw_st/pq $5, 0x38($7)
        hw_ld/pq $5, 0x20($18)          ; /* VMS_PCB_PTBR */
        sll     $5, 13, $5
        hw_st/pq $5, 0x18($7)           ; /* VMS_SCR_PTBR */
        hw_ld/pq $4, 0x28($18)          ; /* VMS_PCB_ASN */
        and     $4, 0xFF, $4
        sll     $4, 39, $4
        hw_ld/pq $5, 0x30($18)          ; /* VMS_PCB_ASTSR_EN */
        and     $5, 0xFF, $5
        sll     $5, 5, $5
        bis     $4, $5, $4
        hw_ld/pq $5, 0x38($18)          ; /* VMS_PCB_FEN */
        srl     $5, 63, $20
        hw_st/pq $20, 0x78($7)          ; /* VMS_SCR_DATFX */
        and     $5, 1, $5
        sll     $5, 2, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_mfpr $4, EV6_I_CTL
        lda     $20, -5($31)
        and     $4, $20, $4
        bis     $4, $5, $4
        hw_mtpr $4, EV6_I_CTL
        hw_ld/pq $5, 0x48($18)          ; /* VMS_PCB_UNQ */
        hw_st/pq $5, 0x58($7)           ; /* VMS_SCR_UNIQUE */
        lda     $4, 31($31)
        sll     $4, 8, $4
        hw_st/pq $4, 0x00($7)           ; /* VMS_SCR_PS = IPL 31 */
        hw_mtpr $31, EV6_CM
        hw_mtpr $31, EV6_IER
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        lda     $0, 0($31)
        bic     $17, 3, $17             ; /* ensure non-PAL target PC */
        hw_ret_stall ($17)

pal_mtpr_scbb_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        bic     $6, 3, $6
        beq     $16, 1f
        lda     $4, 0x28($31)
        sll     $4, 12, $4              ; /* 0x28000 = OpenVMS PAL_BASE */
        hw_mtpr $4, EV6_PAL_BASE
        lda     $7, 0x1000($4)          ; /* 0x29000 = VMS scratch */
        hw_st/pq $23, 0x10($7)          ; /* VMS_SCR_PCBB */
        hw_ld/pq $5, PCB_PTBR($23)
        sll     $5, 13, $5
        hw_st/pq $5, 0x18($7)           ; /* VMS_SCR_PTBR */
        hw_st/pq $21, 0x60($7)          ; /* VMS_SCR_VPTB */
        sll     $16, 13, $5
        hw_st/pq $5, 0x08($7)           ; /* VMS_SCR_SCBB */
        hw_st/pq $30, 0x20($7)          ; /* VMS_SCR_KSP */
        hw_st/pq $31, 0x28($7)          ; /* VMS_SCR_ESP */
        hw_st/pq $31, 0x30($7)          ; /* VMS_SCR_SSP */
        hw_st/pq $31, 0x38($7)          ; /* VMS_SCR_USP */
        hw_st/pq $31, 0x40($7)          ; /* VMS_SCR_PRBR */
        hw_st/pq $31, 0x48($7)          ; /* VMS_SCR_MCES */
        hw_st/pq $31, 0x50($7)          ; /* VMS_SCR_WHAMI */
        hw_st/pq $31, 0x78($7)          ; /* VMS_SCR_DATFX */
        lda     $5, 31($31)
        sll     $5, 8, $5
        hw_st/pq $5, 0x00($7)           ; /* VMS_SCR_PS */
        hw_mtpr $31, EV6_IER
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
1:      hw_ret_stall ($6)

pal_wrasn_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_st/pl $16, PCB_ASN($23)
        and     $16, 0xFF, $4
        sll     $4, 39, $4
        hw_ld/pq $5, PCB_FLAGS($23)
        and     $5, 1, $5
        sll     $5, 2, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_ret_stall ($6)

pal_clrfen_cont:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_I_CTL
        lda     $5, -5($31)
        and     $4, $5, $4
        hw_mtpr $4, EV6_I_CTL
        hw_ld/pq $4, PCB_FLAGS($23)
        lda     $7, -2($31)
        and     $4, $7, $4
        hw_st/pq $4, PCB_FLAGS($23)
        hw_mfpr $4, EV6_PCTX
        and     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_ret_stall ($6)

; /* ======================================================================
;  * Privileged CALL_PAL Vectors (0x2000 + (fnc << 6))
;  * ====================================================================== */

        .org    PALO_CALLPR + (0x00 << 6)   ; /* halt */
pal_halt:
        call_pal 0x00

        .org    PALO_CALLPR + (0x01 << 6)   ; /* cflush */
pal_cflush:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x02 << 6)   ; /* draina */
pal_draina:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x03 << 6)   ; /* ldqp */
pal_ldqp:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ld/pq $0, 0($16)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x04 << 6)   ; /* stqp */
pal_stqp:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_st/pq $17, 0($16)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x09 << 6)   ; /* cserve */
pal_cserve:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0A << 6)   ; /* swppal */
pal_swppal:
        br      $31, pal_swppal_cont

        .org    PALO_CALLPR + (0x0D << 6)   ; /* wripir */
pal_wripir:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0E << 6)   ; /* mfpr_ipl */
pal_mfpr_ipl:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $0, SCR_IPL($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0F << 6)   ; /* mtpr_ipl */
pal_mtpr_ipl:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $0, SCR_IPL($4)
        lda     $4, 0($16)
        bsr     $20, ev6_apply_ipl
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x10 << 6)   ; /* rdmces */
pal_rdmces:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $0, SCR_MCES($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x11 << 6)   ; /* wrmces */
pal_wrmces:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $16, SCR_MCES($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x12 << 6)   ; /* mfpr_pcbb */
pal_mfpr_pcbb:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($23)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x13 << 6)   ; /* wrvirbnd */
pal_wrvirbnd:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $16, SCR_VIRBND($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x14 << 6)   ; /* wrsysptbr */
pal_wrsysptbr:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $16, SCR_SYSPTBR($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x15 << 6)   ; /* mfpr_ptbr */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ld/pq $0, PCB_PTBR($23)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x16 << 6)   ; /* mfpr_scbb */
pal_mfpr_scbb:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($31)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x17 << 6)   ; /* mtpr_scbb (OpenVMS APB.EXE handoff) */
pal_mtpr_scbb:
        br      $31, pal_mtpr_scbb_cont

        .org    PALO_CALLPR + (0x1B << 6)   ; /* mtpr_tbia */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x1C << 6)   ; /* mtpr_tbiap */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $31, EV6_ITB_IAP
        hw_mtpr $31, EV6_DTB_IAP
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x1D << 6)   ; /* mtpr_tbis */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $16, EV6_ITB_IS
        hw_mtpr $16, EV6_DTB_IS0
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x24 << 6)   ; /* mtpr_tbisd */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $16, EV6_DTB_IS0
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x25 << 6)   ; /* mtpr_tbisi */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $16, EV6_ITB_IS
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x29 << 6)   ; /* mfpr_vptb */
pal_mfpr_vptb:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($21)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x2A << 6)   ; /* mtpr_vptb */
pal_mtpr_vptb:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $21, 0($16)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x2B << 6)   ; /* wrfen */
pal_wrfen:
        br      $31, pal_wrfen_cont

        .org    PALO_CALLPR + (0x2D << 6)   ; /* wrvptptr */
pal_wrvptptr:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $21, 0($16)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x2E << 6)   ; /* wrasn */
pal_wrasn:
        br      $31, pal_wrasn_cont

        .org    PALO_CALLPR + (0x30 << 6)   ; /* swpctx */
pal_swpctx:
        br      $31, pal_swpctx_cont

        .org    PALO_CALLPR + (0x31 << 6)   ; /* wrval */
pal_wrval:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $16, SCR_SYSVAL($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x32 << 6)   ; /* rdval */
pal_rdval:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $0, SCR_SYSVAL($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x33 << 6)   ; /* tbi */
pal_tbi:
        br      $31, pal_tbi_cont

        .org    PALO_CALLPR + (0x34 << 6)   ; /* wrent */
pal_wrent:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        and     $17, 7, $5
        s8addq  $5, $4, $4
        hw_st/pq $16, 0($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x35 << 6)   ; /* swpipl */
pal_swpipl:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $0, SCR_IPL($4)
        lda     $4, 0($16)
        bsr     $20, ev6_apply_ipl
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x36 << 6)   ; /* rdps */
pal_rdps:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $0, EV6_CM
        beq     $0, 1f
        lda     $0, 8($31)
1:      hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $4, SCR_IPL($4)
        and     $4, 7, $4
        bis     $0, $4, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x37 << 6)   ; /* wrkgp */
pal_wrkgp:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $22, 0($16)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x38 << 6)   ; /* wrusp */
pal_wrusp:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_st/pq $16, PCB_USP($23)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x39 << 6)   ; /* wrperfmon */
pal_wrperfmon:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($31)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3A << 6)   ; /* rdusp */
pal_rdusp:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ld/pq $0, PCB_USP($23)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3C << 6)   ; /* whami */
pal_whami:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_ld/pq $0, SCR_WHAMI($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3D << 6)   ; /* retsys */
pal_retsys:
        hw_ld/vq $7, 0($30)             ; /* pre-touch stack frame (DTBM-safe) */
        hw_ld/vq $7, 16($30)
        hw_ld/vq $4, 0($30)             ; /* ps */
        hw_ld/vq $6, 8($30)             ; /* pc */
        hw_ld/vq $29, 16($30)           ; /* gp */
        lda     $30, 48($30)
        hw_st/pq $30, PCB_KSP($23)
        hw_ld/pq $30, PCB_USP($23)
        lda     $4, 24($31)             ; /* CM = user (3 << 3) */
        hw_mtpr $4, EV6_CM
        lda     $4, 0($31)
        bsr     $20, ev6_apply_ipl
        bic     $6, 3, $6               ; /* ensure non-PAL return PC */
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3E << 6)   ; /* wtint */
pal_wtint:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($31)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3F << 6)   ; /* rti */
pal_rti:
        br      $31, pal_rti_cont

; /* ======================================================================
;  * Unprivileged CALL_PAL Vectors (0x3000 + ((fnc & 0x3F) << 6))
;  * ====================================================================== */

        .org    PALO_CALLUNPR + ((0x80 & 0x3F) << 6)   ; /* bpt */
pal_bpt:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $31, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_IF($4)
        br      $31, ev6_deliver_kern

        .org    PALO_CALLUNPR + ((0x81 & 0x3F) << 6)   ; /* bugchk */
pal_bugchk:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        lda     $5, 1($31)              ; /* OSF_IF_BUGCHK = 1 */
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $31, SCR_NEW_A1($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_IF($4)
        br      $31, ev6_deliver_kern

        .org    PALO_CALLUNPR + ((0x83 & 0x3F) << 6)   ; /* callsys */
pal_callsys:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        hw_st/pq $16, SCR_NEW_A0($4)
        hw_st/pq $17, SCR_NEW_A1($4)
        hw_st/pq $18, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_SYS($4)
        br      $31, ev6_deliver_kern

        .org    PALO_CALLUNPR + ((0x86 & 0x3F) << 6)   ; /* imb */
pal_imb:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret_stall ($6)

        .org    PALO_CALLUNPR + ((0x92 & 0x3F) << 6)   ; /* urti */
pal_urti:
        br      $31, pal_urti_cont

        .org    PALO_CALLUNPR + ((0x9E & 0x3F) << 6)   ; /* rdunique */
pal_rdunique:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ld/pq $0, PCB_UNIQUE($23)
        hw_ret  ($6)

        .org    PALO_CALLUNPR + ((0x9F & 0x3F) << 6)   ; /* wrunique */
pal_wrunique:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_st/pq $16, PCB_UNIQUE($23)
        hw_ret  ($6)

        .org    PALO_CALLUNPR + ((0xAA & 0x3F) << 6)   ; /* gentrap */
pal_gentrap:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, PAL_SCRATCH_OFF($4)
        lda     $5, 2($31)
        hw_st/pq $5, SCR_NEW_A0($4)
        hw_st/pq $16, SCR_NEW_A1($4)
        hw_st/pq $31, SCR_NEW_A2($4)
        hw_ld/pq $5, SCR_ENT_IF($4)
        br      $31, ev6_deliver_kern

        .org    PALO_CALLUNPR + ((0xAE & 0x3F) << 6)   ; /* clrfen */
pal_clrfen:
        br      $31, pal_clrfen_cont

; /* ======================================================================
;  * Extended Helpers (0x3C00 .. 0x3FFF): Safe URTI with Page-Table Walk
;  * ====================================================================== */
        .org    0x3C00

; /* Translate user-stack VA in $4 -> PA in $5 (preserves $21,$22,$23; returns via $20).
;  * On TNV/ACV/FOR: backs up EV6_EXC_ADDR by -4 (retry CALL_PAL URTI) and delivers entMM
;  * via ev6_deliver_kern instead of halting in PALmode. */
ev6_urti_va_to_pa:
        sll     $4, 21, $6
        sra     $6, 21, $6
        cmpeq   $6, $4, $6
        beq     $6, ev6_urti_acv        ; /* non-canonical 43-bit VA */
        srl     $4, 41, $6
        and     $6, 3, $6
        cmpeq   $6, 2, $6               ; /* 43-bit KSEG? */
        beq     $6, 1f
        hw_mfpr $6, EV6_CM
        bne     $6, ev6_urti_acv        ; /* user mode cannot read KSEG */
        zapnot  $4, 0x1F, $5
        srl     $4, 40, $6
        and     $6, 1, $6
        sll     $6, 43, $6
        bis     $5, $6, $5
        ret     $31, ($20), 1
1:      hw_ld/pq $5, PCB_PTBR($23)
        sll     $5, 13, $5
        srl     $4, 33, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)              ; /* L1 PTE */
        blbc    $5, 8f
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $4, 23, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)              ; /* L2 PTE */
        blbc    $5, 8f
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $4, 13, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)              ; /* L3 PTE */
        hw_mfpr $6, EV6_CM
        beq     $6, 2f
        ; /* User mode: require URE (bit 11) or Tru64 ERE (bit 9) */
        srl     $5, 9, $7
        and     $7, 5, $7
        beq     $7, ev6_urti_acv
        br      $31, 3f
2:      srl     $5, 8, $7               ; /* Kernel mode: require KRE (bit 8) */
        blbc    $7, ev6_urti_acv
3:      blbc    $5, ev6_urti_tnv        ; /* PTE_V == 0 -> TNV */
        and     $5, 2, $7               ; /* PTE_FOR (bit 1) -> FOR */
        bne     $7, ev6_urti_for
        srl     $5, 32, $5
        sll     $5, 13, $5
        lda     $6, 0x1FFF($31)
        and     $4, $6, $6
        bis     $5, $6, $5
        ret     $31, ($20), 1
8:      srl     $5, 8, $7               ; /* Invalid L1/L2: KRE=0 -> ACV, else TNV */
        blbc    $7, ev6_urti_acv
ev6_urti_tnv:
        lda     $7, 0($31)              ; /* OSF_MMCSR_TNV */
        br      $31, ev6_urti_mmf
ev6_urti_acv:
        lda     $7, 1($31)              ; /* OSF_MMCSR_ACV */
        br      $31, ev6_urti_mmf
ev6_urti_for:
        lda     $7, 2($31)              ; /* OSF_MMCSR_FOR */
ev6_urti_mmf:
        hw_mfpr $6, EV6_EXC_ADDR
        bic     $6, 3, $6
        subq    $6, 4, $6               ; /* Retry CALL_PAL URTI after page-in */
        hw_mfpr $5, EV6_PAL_BASE
        lda     $5, PAL_SCRATCH_OFF($5)
        hw_st/pq $4, SCR_NEW_A0($5)
        hw_st/pq $7, SCR_NEW_A1($5)
        hw_st/pq $31, SCR_NEW_A2($5)    ; /* read = 0 */
        hw_ld/pq $5, SCR_ENT_MM($5)
        br      $31, ev6_deliver_kern

; /* OS QUIRK (Tru64 UNIX 5.1B libpthread): CALL_PAL 0x92 (urti) is a user-mode
;  * fast return with an 8-qword stack frame:
;  *   0x00(sp)=r28, 0x08(sp)=new_sp, 0x10(sp)=ps, 0x18(sp)=pc,
;  *   0x20(sp)=gp,  0x28(sp)=a0,     0x30(sp)=a1, 0x38(sp)=a2.
;  * Validates & translates frame physically before modifying registers so paged-out
;  * user stacks fault cleanly to entMM instead of halting in PALmode. */
pal_urti_cont:
        lda     $4, 0($30)
        bsr     $20, ev6_urti_va_to_pa  ; /* $5 = PA(sp) */
        lda     $6, 0x1FFF($31)
        and     $30, $6, $6
        lda     $7, 0x1FC0($31)
        cmpule  $6, $7, $6
        beq     $6, 20f                 ; /* Crosses 8KB page boundary? */
        ; /* Fast path: entire 64B frame on one page */
        hw_ld/pq $28, 0($5)             ; /* r28 */
        hw_ld/pq $7,  8($5)             ; /* target sp */
        hw_ld/pq $6,  24($5)            ; /* target pc */
        hw_ld/pq $29, 32($5)            ; /* gp */
        hw_ld/pq $16, 40($5)            ; /* a0 */
        hw_ld/pq $17, 48($5)            ; /* a1 */
        hw_ld/pq $18, 56($5)            ; /* a2 */
        lda     $30, 0($7)              ; /* sp = target sp */
        bic     $6, 3, $6               ; /* ensure non-PAL return PC */
        hw_ret  ($6)
20:     ; /* Slow path: validate second page first so any fault leaves all regs intact */
        lda     $4, 56($30)
        bsr     $20, ev6_urti_va_to_pa  ; /* $5 = PA(sp + 56) */
        hw_ld/pq $18, 0($5)             ; /* a2 */
        lda     $4, 48($30)
        bsr     $20, ev6_urti_va_to_pa
        hw_ld/pq $17, 0($5)             ; /* a1 */
        lda     $4, 40($30)
        bsr     $20, ev6_urti_va_to_pa
        hw_ld/pq $16, 0($5)             ; /* a0 */
        lda     $4, 32($30)
        bsr     $20, ev6_urti_va_to_pa
        hw_ld/pq $29, 0($5)             ; /* gp */
        lda     $4, 0($30)
        bsr     $20, ev6_urti_va_to_pa
        hw_ld/pq $28, 0($5)             ; /* r28 */
        lda     $4, 8($30)
        bsr     $20, ev6_urti_va_to_pa
        hw_ld/pq $7, 0($5)              ; /* target sp -> SCR_TMP0 */
        hw_mfpr $6, EV6_PAL_BASE
        lda     $6, PAL_SCRATCH_OFF($6)
        hw_st/pq $7, SCR_TMP0($6)
        lda     $4, 24($30)
        bsr     $20, ev6_urti_va_to_pa  ; /* clobbers $6,$7; returns PA(sp+24) in $5 */
        hw_ld/pq $6, 0($5)              ; /* target pc */
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, PAL_SCRATCH_OFF($7)
        hw_ld/pq $30, SCR_TMP0($7)      ; /* sp = target sp */
        bic     $6, 3, $6               ; /* ensure non-PAL return PC */
        hw_ret  ($6)

        .org    0x4000
pal_ev6_osf1_end:
