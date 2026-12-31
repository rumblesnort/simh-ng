; entry_resident.S: Resident Chipset, PT, & HWRPB Setup (Relocated Below 2MB)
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
;   [PALSDG] PALcode System Design Guide (EC-QFGLC-TE), Ch. 2.2 ("SROM Power-Up
;            Handoff Parameters a0..a5") & Ch. 5 ("Early Hardware Initialization")
;   [PYXIS]  21174 Core Logic Technical Reference & PWS 433au (Miata) Manual
;            (EK-ALMIA-UI), Ch. 2-3 (CSR_CNFG BWEN, Interrupt Mask, Window 0)
;   [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EY-T132E-DP):
;            - Part I, Ch. 5: 3-Level 8KB Page Table Format
;            - Part III, Ch. 26, Sec. 26.1: HWRPB (0x2000), Slot, MEMDSC, CTB, CRB
; =============================================================================

    .align 3
_resident_srom_entry:
    ; Step 1: Capture SROM handoff parameters ([PALSDG] Sec. 2.2)
    ;   a0 (r16) = CPU ID / EV56, a1 (r17) = good memory size,
    ;   a5 (r21) = bits 7:0 model idx (0..5), bit 8 SRM graphics CTB flag
    LI      sp, SRM_STACK_PA
    SRL     r21, 8, r8
    AND     r8, 1, r8
    HW_ST/VQ r8, 8(sp)                  ; Save SRM graphics console flag at SRM_STACK_PA + 8
    AND     r21, 0xFF, r21
    CMPULT  r21, 6, r9
    BNE     r9, 0f
    MOV     0, r21
0:
    HW_ST/VQ r21, 0(sp)                 ; Save Miata model index at SRM_STACK_PA + 0
    LI      r8, 0x1000000               ; Minimum sanity floor = 16 MB
    CMPULT  a1, r8, r9
    BEQ     r9, 1f
    LI      a1, 0x10000000              ; Default 256 MB if caller didn't populate a1
1:
    HW_MTPR a1, PT_MEMSIZE
    HW_MTPR r31, PT_WHAMI
    HW_MTPR r31, PT_SYSVAL
    HW_MTPR r31, PT_UNIQUE
    HW_MTPR r31, PT_MCES
    HW_MTPR r31, PT_KGP
    HW_MTPR r31, PT_PS

    ; Step 2: Program EV56 PAL_BASE & CPU Execution State ([EV5HRM] Sec. 5.1-5.2)
    LI      r8, PAL_CONSOLE_BASE
    HW_MTPR r8, EV5_PAL_BASE
    LI      r8, ICSR_INIT_VAL
    HW_MTPR r8, EV5_ICSR
    LI      r8, MCSR_INIT_VAL
    HW_MTPR r8, EV5_MCSR
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ALT_MODE
    HW_MTPR r31, EV5_ITB_ASN
    HW_MTPR r31, EV5_DTB_ASN
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    MOV     31, r8
    HW_MTPR r8, EV5_IPL
    LI      r8, (1 << CC_CTL_ENB_BIT)
    HW_MTPR r8, EV5_CC_CTL

    ; Step 3: Initialize 21174 Pyxis Core Logic Chipset ([PYXIS] Ch. 3)
    ; Enable Byte/Word I/O transactions (BWEN=1) at PYXIS_CSR_BASE + 0x140
    LI      r8, PYXIS_CSR_BASE
    MOV     1, r9                       ; CIA_CNFG_BWEN = 0x1
    HW_ST/VQ r9, PYXIS_CSR_CNFG(r8)
    ; Clear pending Pyxis error status & configure 1GB DMA Window 1 (0x40000000 -> PA 0)
    ; INTENTIONAL QUIRK: Keep Window 0 disabled and place the 1GB direct DMA window in
    ; Window 1. Digital UNIX, Tru64, NetBSD, and OpenBSD work around CIA/Pyxis DMA errata
    ; by overwriting Window 0 with an 8MB SG window (0x00800003) while assuming SRM's 1GB
    ; direct window lives in Window 1.
    LI      r9, 0x00000FFF
    LI      r10, PYXIS_CSR_BASE + 0x8200
    HW_ST/VQ r9, 0(r10)                 ; Clear PYXIS_ERR (W1C)
    LI      r8, PYXIS_WIN_BASE + 0x400
    HW_ST/VQ r31, 0x000(r8)             ; W0_BASE = 0 (disabled)
    LI      r8, PYXIS_WIN_BASE + 0x500
    LI      r9, 0x40000001              ; W1_BASE = 1GB | W_EN
    HW_ST/VQ r9, 0x000(r8)
    LI      r9, 0x3FF00000              ; W1_MASK = 1GB - 1MB
    HW_ST/VQ r9, 0x040(r8)
    HW_ST/VQ r31, 0x080(r8)             ; T1_BASE = 0
    ; Mask Pyxis PCI interrupts cleanly while in polled console.
    ; INTENTIONAL QUIRK: Leave PYXIS_INT_HILO and PYXIS_RT_COUNT unmodified; real Miata
    ; MX5 vs. MiataGL SRM V7.2-1 handoff inconsistencies caused OS kernels to preserve
    ; SRM's pre-configured polarity/routing state rather than reprogramming them.
    ; Unmask Pyxis bit 7 (0x80, 82378ZB SIO 8259A PIC cascade) while masking all
    ; PCI lines; individual ISA IRQs remain masked in 8259A IMR until an OS
    ; enables them (Digital UNIX / Tru64 RMW PYXIS_INT_MASK preserving bit 7).
    LI      r8, PYXIS_INT_BASE
    MOV     0x80, r9
    HW_ST/VQ r9, PYXIS_INT_MASK(r8)
    ; Configure disjoint Sparse Mem (0x80C) and Sparse I/O A/B (0x02000000) ([PYXIS] Ch. 3)
    LI      r8, PYXIS_CSR_BASE + 0x400
    LI      r9, 0x0000080C              ; HAE_MEM: Sparse Mem0 0..128MB, Mem1 128..192MB, Mem2 192..224MB
    HW_ST/VQ r9, 0x00(r8)
    LI      r9, 0x02000000              ; HAE_IO: Sparse IO A = 0x02000000, B = 0x00000000
    HW_ST/VQ r9, 0x40(r8)
    MB

    ; Step 4: Initialize Legacy ISA SIO & Miata PCI Topology via KSEG BWX I/O
    BSR     ra, srm_uart_init
    BSR     ra, srm_pic_rtc_init
    BSR     ra, srm_pci_init

    ; Step 5: Build 3-level SRM Bootstrap Page Tables at SRM_BOOTPT_PA (0x040000)
    BSR     ra, srm_build_boot_pt

    ; Step 6: Build HWRPB at 0x2000, CPU Slot, MEMDSC, CTB, CRB, DSRDB ([AARM3] Ch. 26)
    BSR     ra, srm_build_hwrpb

    ; Step 7: Transition from PALmode into Kernel Mode at srm_console_main (VA = PA + SRM_VA_OFFSET)
    LI      sp, SRM_STACK_PA + SRM_VA_OFFSET
    LI      r1, srm_console_main + SRM_VA_OFFSET
    BIC     r1, 3, r1
    HW_MTPR r1, EV5_EXC_ADDR
    HW_REI

; -----------------------------------------------------------------------------
; Initialize 8259A PIC (masked), MC146818 RTC ([PYXIS] SIO)
; -----------------------------------------------------------------------------
srm_pic_rtc_init:
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
    MOV     0x11, r2                    ; ICW1
    STB     r2, PIC1_CMD_PORT(r1)
    STB     r2, PIC2_CMD_PORT(r1)
    MOV     0x08, r2                    ; ICW2 vector base 0x08
    STB     r2, PIC1_DATA_PORT(r1)
    MOV     0x70, r2                    ; Slave base 0x70
    STB     r2, PIC2_DATA_PORT(r1)
    MOV     0x04, r2                    ; ICW3 cascade IRQ2
    STB     r2, PIC1_DATA_PORT(r1)
    MOV     0x02, r2
    STB     r2, PIC2_DATA_PORT(r1)
    MOV     0x01, r2                    ; ICW4 8086 mode
    STB     r2, PIC1_DATA_PORT(r1)
    STB     r2, PIC2_DATA_PORT(r1)
    MOV     0xFF, r2                    ; OCW1 mask all
    STB     r2, PIC1_DATA_PORT(r1)
    STB     r2, PIC2_DATA_PORT(r1)
    ; Configure MC146818 RTC (Reg A = 0x26 -> 1024 Hz periodic rate, Reg B = 0x06 -> DM binary | 24h)
    MOV     RTC_REG_A, r2
    STB     r2, RTC_ADDR_PORT(r1)
    MOV     0x26, r2
    STB     r2, RTC_DATA_PORT(r1)
    MOV     RTC_REG_B, r2
    STB     r2, RTC_ADDR_PORT(r1)
    MOV     0x06, r2
    STB     r2, RTC_DATA_PORT(r1)
    MB
    RET     (ra)

; -----------------------------------------------------------------------------
; Enumerate & Configure Miata PCI0/PCI1 Devices ([PYXIS] Ch. 4; PCI Local Bus 2.1)
; - Bus 0, Slot 20: DEC 21152 PCI-to-PCI Bridge (open IO 0x8000..0x9FFF, Mem 0x04000000..0x07FFFFFF)
; - Bus 1, Slot 7..12: DEC 21143 Tulip NICs, QLogic ISP1020 SCSI, KZPAC, VGA (Sparse Mem0)
; -----------------------------------------------------------------------------
srm_pci_init:
    ; 1. DEC 21152 P2P Bridge (Bus 0, Slot 20, Func 0 via BWX_CFG0)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG0_BASE + (20 << 11)
    LI      r2, 0x20010100              ; Lat=0x20, Sub=1, Sec=1, Pri=0
    STL     r2, 0x18(r1)
    LI      r2, 0x9080                  ; I/O Base=0x8000 (0x80), I/O Limit=0x9FFF (0x90)
    STW     r2, 0x1C(r1)
    LI      r2, 0x07FF0400              ; Mem Base=0x04000000, Mem Limit=0x07FFFFFF (within Sparse Mem0)
    STL     r2, 0x20(r1)
    LI      r2, 0x0000FFF0              ; Close Prefetch Mem window (Base > Limit)
    STL     r2, 0x24(r1)
    MOV     0x07, r2                    ; Command: IO + Mem + BusMaster
    STW     r2, 0x04(r1)

    ; 2. QLogic ISP1020 SCSI Controller (Bus 1, Slot 8, Func 0 via BWX_CFG1)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (8 << 11)
    LI      r2, 0x8401                  ; BAR0 = I/O 0x8400
    STL     r2, 0x10(r1)
    LI      r2, 0x04100000              ; BAR1 = Mem 0x04100000 (Sparse Mem0)
    STL     r2, 0x14(r1)
    MOV     0x07, r2                    ; Command: IO + Mem + BusMaster
    STW     r2, 0x04(r1)
    MOV     12, r2                      ; INTENTIONAL QUIRK: Miata SRM shifted PCI IRQ (bit 20 - 8 = 12) for OSes
    STB     r2, 0x3C(r1)

    ; 3. DEC 21143 Tulip NIC (TU0 on Bus 0, Slot 3 = real Miata onboard 21143, IdSel 14)
    ; OS QUIRK (Linux miata_map_irq): moved from PCI1 slot 7 to 00:03.0 (Pyxis bit 8, outside 21152 bridge windows).
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG0_BASE + (3 << 11)
    LDL     r2, 0x00(r1)
    ADDL    r2, 1, r3                   ; Check if populated (!= 0xFFFFFFFF)
    BEQ     r3, 1f
    LI      r2, 0x1001                  ; BAR0 = I/O 0x1000 (Bus 0, outside 21152 bridge window)
    STL     r2, 0x10(r1)
    LI      r2, 0x01000000              ; BAR1 = Mem 0x01000000 (Sparse Mem0)
    STL     r2, 0x14(r1)
    MOV     0x07, r2
    STW     r2, 0x04(r1)
    MOV     0, r2                       ; Pyxis IRQ bit 8 -> SRM dec 550 irq 0 (8 - 8)
    STB     r2, 0x3C(r1)
1:
    ; 4. Mylex DAC960 / DEC KZPAC-CB (Bus 1, Slot 9, Func 0, if enabled & not Tulip)
    ; OS QUIRK (Linux myrb / NetBSD mlx): BAR0=I/O (0x8800), BAR1=Mem (0x04200000); swapped from Mem/IO so probe succeeds.
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (9 << 11)
    LDL     r2, 0x00(r1)
    ADDL    r2, 1, r3                   ; Check if populated (!= 0xFFFFFFFF)
    BEQ     r3, 2f
    LI      r2, 0x8801                  ; BAR0 = I/O 0x8800 (DAC960PD/PU I/O space)
    STL     r2, 0x10(r1)
    LI      r2, 0x04200000              ; BAR1 = Mem 0x04200000 (KZPAC doorbells, Sparse Mem0)
    STL     r2, 0x14(r1)
    MOV     0x07, r2
    STW     r2, 0x04(r1)
    MOV     13, r2                      ; Pyxis IRQ bit 21 -> SRM dec 550 irq 13 (21 - 8)
    STB     r2, 0x3C(r1)
2:
    ; 4.5. Onboard PCI IDE Controller (Bus 1, Slot 10, Func 0, if enabled)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (10 << 11)
    LDL     r2, 0x00(r1)
    ADDL    r2, 1, r3                   ; Check if populated (!= 0xFFFFFFFF)
    BEQ     r3, 25f
    LI      r2, 0x8E11                  ; BAR0 = Primary CMD I/O 0x8E10 (8B)
    STL     r2, 0x10(r1)
    LI      r2, 0x8E21                  ; BAR1 = Primary CTL I/O 0x8E20 (4B)
    STL     r2, 0x14(r1)
    LI      r2, 0x8E31                  ; BAR2 = Secondary CMD I/O 0x8E30 (8B)
    STL     r2, 0x18(r1)
    LI      r2, 0x8E41                  ; BAR3 = Secondary CTL I/O 0x8E40 (4B)
    STL     r2, 0x1C(r1)
    LI      r2, 0x8E01                  ; BAR4 = Bus Master I/O 0x8E00 (16B)
    STL     r2, 0x20(r1)
    MOV     0x05, r2                    ; Command: IO + BusMaster
    STW     r2, 0x04(r1)
    MOV     6, r2                       ; Pyxis IRQ bit 14 (and 15 for ch1) -> SRM irq 6 (14 - 8)
    STB     r2, 0x3C(r1)
25:
    ; 5. Optional PCI Graphics Adapter (Bus 1, Slot 12, Func 0, if enabled)
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (12 << 11)
    LDL     r2, 0x00(r1)
    ADDL    r2, 1, r3
    BEQ     r3, 3f
    ; Enable VGA legacy I/O & memory forwarding on DEC 21152 P2P Bridge (Bus 0, Slot 20, reg 0x3E)
    LI      r4, 0xFFFFFC0000000000 | PYXIS_BWX_CFG0_BASE + (20 << 11)
    LDWU    r5, 0x3E(r4)
    BIS     r5, 0x08, r5                ; Bridge Control bit 3 = VGA Enable
    STW     r5, 0x3E(r4)
    ; Probe BAR0 and BAR1 types (bit 0 = 1 -> I/O, 0 -> Memory)
    ; OS QUIRK (OpenBSD 8.0 tga0): moved BAR0 to 0x06000000 (32MB-aligned); 0x05000000 masked down to 0x04000000..0x05FFFFFF and collided with ISP/KZ.
    LI      r2, 0x06000000              ; BAR0 = Mem 0x06000000 (32MB-aligned, Sparse Mem0)
    STL     r2, 0x10(r1)
    LDL     r2, 0x14(r1)                ; Read BAR1 to check I/O vs Mem
    AND     r2, 1, r3
    BNE     r3, 31f
    LI      r2, 0x05000000              ; BAR1 = Mem 0x05000000 (Millennium/4D40T, Sparse Mem0)
    BR      r31, 32f
31:
    LI      r2, 0x8C01                  ; BAR1 = I/O 0x8C00 (Mach64 I/O)
32:
    STL     r2, 0x14(r1)
    MOV     0x07, r2
    STW     r2, 0x04(r1)
    MOV     14, r2
    STB     r2, 0x3C(r1)
3:
    MB
    RET     (ra)
; -----------------------------------------------------------------------------
srm_build_boot_pt:
    ; Zero 40KB page table block via HW_ST/VQ
    LI      r1, SRM_BOOTPT_PA
    LI      r2, 0xA000
1:
    SUBQ    r2, 8, r2
    ADDQ    r1, r2, r3
    HW_ST/VQ r31, 0(r3)
    BNE     r2, 1b

    LI      r4, 0x1111                  ; PTE bits: KRE|KWE|ASM|V

    ; L1[0] -> PFN(SRM_L2_LOW_PA)
    LI      r2, (SRM_L2_LOW_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)
    ; L1[1] (VA 0x00000002_00000000 32/43-bit console VPTB self-map) -> PFN(SRM_BOOTPT_PA)
    ; Maps L1 page itself at VA 0x200802000 (used by Linux aboot/OSF bootloaders; [AARM3] Ch. 26)
    ; Leave L1[1023] (0xFFFFFFFE_00000000) unmapped so Tru64 vmunix & OpenVMS S0/S1 are free.
    LI      r2, (SRM_BOOTPT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 8(r1)

    ; L2_LOW (leave L2[0] unmapped so VA 0..8MB is free for OS/VMS APB.EXE):
    LI      r1, SRM_L2_LOW_PA
    ; L2[32] -> SRM_L3_HWRPB_PA (VA 0x10000000)
    LI      r2, (SRM_L3_HWRPB_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, (32 * 8)(r1)
    ; L2[64] -> SRM_L3_BOOT_PA (VA 0x20000000)
    LI      r2, (SRM_L3_BOOT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    LDA     r10, 512(r1)
    HW_ST/VQ r2, 0(r10)
    ; L2[128] (VA 0x40000000 -> self-map SRM_L2_LOW_PA for 32-bit console VPTB)
    LI      r2, (SRM_L2_LOW_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    LI      r10, (128 * 8)
    ADDQ    r1, r10, r10
    HW_ST/VQ r2, 0(r10)

    ; Populate L3_HWRPB:
    ;   Entries 0..6   (VA 0x10000000..0x1000DFFF): PFN 1..7   (PA 0x002000..0x00FFFF HWRPB/logout)
    ;   Entry 7        (VA 0x1000E000..0x1000FFFF): 0          (guard page)
    ;   Entries 8..39  (VA 0x10010000..0x1004FFFF): PFN 8..39  (PA 0x010000..0x04FFFF PAL/SRM/PT)
    LI      r1, SRM_L3_HWRPB_PA
    MOV     1, r2
    MOV     7, r3
3:
    SLL     r2, 32, r5
    BIS     r5, r4, r5
    HW_ST/VQ r5, 0(r1)
    ADDQ    r1, 8, r1
    ADDQ    r2, 1, r2
    SUBQ    r3, 1, r3
    BNE     r3, 3b
    ; Guard page at entry 7
    HW_ST/VQ r31, 0(r1)
    ADDQ    r1, 8, r1
    MOV     8, r2
    MOV     32, r3
31:
    SLL     r2, 32, r5
    BIS     r5, r4, r5
    HW_ST/VQ r5, 0(r1)
    ADDQ    r1, 8, r1
    ADDQ    r2, 1, r2
    SUBQ    r3, 1, r3
    BNE     r3, 31b
    ; Entries 48..55 (VA 0x10060000..0x1006FFFF): PFN 48..55 (SRM_MEM_BITMAP_PA)
    LI      r1, SRM_L3_HWRPB_PA + (48 * 8)
    LI      r2, (SRM_MEM_BITMAP_PA >> 13)
    MOV     8, r3
32:
    SLL     r2, 32, r5
    BIS     r5, r4, r5
    HW_ST/VQ r5, 0(r1)
    ADDQ    r1, 8, r1
    ADDQ    r2, 1, r2
    SUBQ    r3, 1, r3
    BNE     r3, 32b

    ; Populate L3_BOOT: initially map VA 0x20000000 -> PA SRM_BOOTBLOCK_PA (1MB)
    LI      r1, SRM_L3_BOOT_PA
    LI      r2, (SRM_BOOTBLOCK_PA >> 13)
    MOV     128, r3
4:
    SLL     r2, 32, r5
    BIS     r5, r4, r5
    HW_ST/VQ r5, 0(r1)
    ADDQ    r1, 8, r1
    ADDQ    r2, 1, r2
    SUBQ    r3, 1, r3
    BNE     r3, 4b

    ; Record PTBR in PT_VMS_PTBR & PT_PTBR
    LI      r1, SRM_BOOTPT_PA
    HW_MTPR r1, PT_VMS_PTBR
    SRL     r1, 13, r2
    HW_MTPR r2, PT_PTBR
    MOV     2, r2
    SLL     r2, 32, r2                  ; Console VPTB = 0x00000002_00000000 (L1[1])
    HW_MTPR r2, EV5_IVPTBR
    HW_MTPR r2, EV5_MVPTBR
    MB
    RET     (ra)

; -----------------------------------------------------------------------------
; Build Hardware Restart Parameter Block (HWRPB) at PA 0x2000
; Source: [AARM3] Part III, Ch. 26, Sec. 26.1, Tables 26-1..26-7
; -----------------------------------------------------------------------------
srm_build_hwrpb:
    ; Clear HWRPB area 0x2000..0x3FFF (8KB)
    LI      r1, HWRPB_PA
    LI      r2, 0x2000
1:
    SUBQ    r2, 8, r2
    ADDQ    r1, r2, r3
    HW_ST/VQ r31, 0(r3)
    BNE     r2, 1b

    LI      r1, HWRPB_PA
    HW_ST/VQ r1, HWRPB_PHYS(r1)
    LI      r2, 0x0000004250525748      ; "HWRPB\0\0\0"
    HW_ST/VQ r2, HWRPB_IDENT(r1)
    MOV     7, r2
    HW_ST/VQ r2, HWRPB_REVISION(r1)
    LI      r2, 0x1000
    HW_ST/VQ r2, HWRPB_SIZE(r1)
    HW_ST/VQ r31, HWRPB_CPUID(r1)
    LI      r2, ALPHA_PAGE_SIZE
    HW_ST/VQ r2, HWRPB_PAGESIZE(r1)
    MOV     40, r2
    HW_ST/VQ r2, HWRPB_PA_BITS(r1)
    MOV     127, r2
    HW_ST/VQ r2, HWRPB_MAX_ASN(r1)
    LI      r2, 0x3334303334375941      ; "AY743043"
    HW_ST/VQ r2, HWRPB_SSN(r1)
    LDA     r2, 0x3033(r31)             ; "30\0..."
    HW_ST/VQ r2, HWRPB_SSN + 8(r1)
    MOV     ST_DEC_MIATA, r2            ; Systype 30 = Digital PWS 433au Miata
    HW_ST/VQ r2, HWRPB_SYSTYPE(r1)
    MOV     5, r2                       ; INTENTIONAL QUIRK: Miata SRM reports SYSVAR=5 (EV5) so OpenVMS 8.4 loads 1E05 (no 1E07 exists)
    HW_ST/VQ r2, HWRPB_SYSVAR(r1)
    MOV     1, r2
    HW_ST/VQ r2, HWRPB_SYSREV(r1)
    LI      r2, 0x00400000              ; 1024 * 4096 Hz clock
    HW_ST/VQ r2, HWRPB_INTR_FREQ(r1)
    ; Look up Miata model table entry (64 bytes/entry, index at SRM_STACK_PA + 0)
    LI      r10, SRM_STACK_PA
    HW_LD/VQ r10, 0(r10)
    CMPULT  r10, 6, r9
    BNE     r9, 1f
    MOV     0, r10
1:
    SLL     r10, 6, r10
    LI      r11, miata_model_tab
    ADDQ    r10, r11, r10               ; r10 = &miata_model_tab[cpu_model]
    HW_LD/VQ r2, 0x00(r10)              ; cycle_freq (Hz)
    HW_ST/VQ r2, HWRPB_CYCLE_FREQ(r1)
    MOV     2, r2
    SLL     r2, 32, r2
    HW_ST/VQ r2, HWRPB_VPTB(r1)
    ; Sub-table counts and offsets
    MOV     1, r2
    HW_ST/VQ r2, HWRPB_NUM_CPU(r1)
    LI      r2, 640
    HW_ST/VQ r2, HWRPB_CPU_SZ(r1)
    LI      r2, 0x0180
    HW_ST/VQ r2, HWRPB_CPU_OFF(r1)
    MOV     1, r2
    HW_ST/VQ r2, HWRPB_N_CTB(r1)
    LI      r2, 320
    HW_ST/VQ r2, HWRPB_CTB_SZ(r1)
    LI      r2, 0x0400
    HW_ST/VQ r2, HWRPB_CTB_OFF(r1)
    LI      r2, 0x0580
    HW_ST/VQ r2, HWRPB_CRB_OFF(r1)
    LI      r2, 0x0700
    HW_ST/VQ r2, HWRPB_MDT_OFF(r1)
    LI      r2, HWRPB_PA + 0x0A00       ; INTENTIONAL QUIRK: DU40E/Tru64 treat rpb_config_off (0x0D0) as PA 0x2A00, not offset 0x0A00
    HW_ST/VQ r2, HWRPB_CONFIG_OFF(r1)
    LI      r2, 0x0900
    HW_ST/VQ r2, HWRPB_DSRDB_OFF(r1)

    ; --- Per-CPU Slot 0 at 0x2180 ([AARM3] Sec. 26.1.3 Table 26-2) ---
    LI      r3, HWRPB_PA + 0x0180
    LI      r2, 0x1EC                   ; PL|PM|PV|CV|PP|PA
    HW_ST/VQ r2, 0x080(r3)
    LI      r2, 0x4000
    HW_ST/VQ r2, 0x088(r3)              ; pal_mem_size
    LI      r2, 0x1000
    HW_ST/VQ r2, 0x090(r3)              ; pal_scratch_size
    LI      r2, PAL_CONSOLE_BASE
    HW_ST/VQ r2, 0x098(r3)              ; pal_mem_pa
    LI      r2, 0x03C000
    HW_ST/VQ r2, 0x0A0(r3)              ; pal_scratch_pa (above SRM_STACK_PA, below SRM_BOOTPT_PA)
    LI      r2, 0x0001000100010702
    HW_ST/VQ r2, 0x0A8(r3)              ; Active Console pal_revision (7.2-1)
    MOV     5, r2                       ; INTENTIONAL QUIRK: Report EV5 major type 5 (not EV56=7) for OpenVMS 1E05; Unix/Linux use AMASK for BWX
    HW_ST/VQ r2, 0x0B0(r3)
    LI      r2, 0x6000
    HW_ST/VQ r2, 0x0D8(r3)              ; logout_area_pa
    LI      r2, 0x400
    HW_ST/VQ r2, 0x0E0(r3)              ; logout_area_len
    LI      r2, 0x0001000100010702
    HW_ST/VQ r2, 0x1D0(r3)              ; palcode_avail[0] (Console)
    HW_ST/VQ r2, 0x1D8(r3)              ; palcode_avail[1] (OpenVMS)
    LI      r2, 0x0001000200020702
    HW_ST/VQ r2, 0x1E0(r3)              ; palcode_avail[2] (OSF/1)

    ; --- CTB at 0x2400 (Format 4 Workstation/Serial CTB; [AARM3] Ch. 26, Sec. 26.1.3) ---
    ; +0x00 ctb_type=4, +0x08 ctb_unit=0, +0x10 rsvd=0, +0x18 ctb_len=288 (320 - 32),
    ; +0x20 ctb_ipl=21 (0x15), +0x28/+0x30 intr vecs (0x840 serial / 0x810 graphics kbd),
    ; +0x38 ctb_term_type (2=CTB_PRINTERPORT serial, 3=CTB_GRAPHICS),
    ; +0xF0 ctb_turboslot (0 serial, 0x0003010C PCI1 slot 12 graphics).
    LI      r3, HWRPB_PA + 0x0400
    MOV     4, r2
    HW_ST/VQ r2, 0x000(r3)              ; ctb_type = 4 (CTB_TYPE4)
    HW_ST/VQ r31, 0x008(r3)             ; ctb_unit = 0
    HW_ST/VQ r31, 0x010(r3)             ; ctb_reserved = 0
    LI      r2, 288
    HW_ST/VQ r2, 0x018(r3)              ; ctb_len = 288 (320 - 32)
    LI      r2, 21                      ; Pyxis device IPL (0x15)
    HW_ST/VQ r2, 0x020(r3)              ; ctb_ipl = 21
    LI      r11, SRM_STACK_PA
    HW_LD/VQ r9, 8(r11)                 ; r9 = 1 if SET VGA GRAPHICS
    BNE     r9, _ctb_graphics
    LI      r2, 0x840
    HW_ST/VQ r2, 0x028(r3)              ; ctb_tintr_vec = 0x840 (COM1 IRQ 4)
    HW_ST/VQ r2, 0x030(r3)              ; ctb_rintr_vec = 0x840
    MOV     2, r2
    HW_ST/VQ r2, 0x038(r3)              ; ctb_term_type = 2 (CTB_PRINTERPORT serial)
    BR      r31, _ctb_done
_ctb_graphics:
    LI      r2, 0x810
    HW_ST/VQ r2, 0x028(r3)              ; ctb_tintr_vec = 0x810 (ISA KBD IRQ 1)
    HW_ST/VQ r2, 0x030(r3)              ; ctb_rintr_vec = 0x810
    MOV     3, r2
    HW_ST/VQ r2, 0x038(r3)              ; ctb_term_type = 3 (CTB_GRAPHICS)
    MOV     2, r2
    HW_ST/VQ r2, 0x040(r3)              ; ctb_keybd_type = 2 (PCXAL US PS/2)
    MOV     8, r2
    HW_ST/VQ r2, 0x078(r3)              ; ctb_font_width = 8
    MOV     16, r2
    HW_ST/VQ r2, 0x080(r3)              ; ctb_font_height = 16
    LI      r2, 640
    HW_ST/VQ r2, 0x088(r3)              ; ctb_mon_width = 640
    LI      r2, 480
    HW_ST/VQ r2, 0x090(r3)              ; ctb_mon_height = 480
    LI      r2, 75
    HW_ST/VQ r2, 0x098(r3)              ; ctb_dpi = 75
    MOV     8, r2
    HW_ST/VQ r2, 0x0A0(r3)              ; ctb_planes = 8
    LI      r2, 64
    HW_ST/VQ r2, 0x0A8(r3)              ; ctb_cur_width = 64
    HW_ST/VQ r2, 0x0B0(r3)              ; ctb_cur_height = 64
    MOV     1, r2
    HW_ST/VQ r2, 0x0B8(r3)              ; ctb_head_cnt = 1
    LI      r2, 0x0003010C              ; ctb_turboslot: type=3(PCI), bus=1, slot=12
    HW_ST/VQ r2, 0x0F0(r3)
_ctb_done:

    ; --- CRB at 0x2580 ---
    LI      r3, HWRPB_PA + 0x0580
    LI      r2, _srm_crb_dispatch_pd + SRM_VA_OFFSET
    HW_ST/VQ r2, 0x000(r3)
    LI      r2, _srm_crb_dispatch_pd
    HW_ST/VQ r2, 0x008(r3)
    LI      r2, _srm_crb_fixup_pd + SRM_VA_OFFSET
    HW_ST/VQ r2, 0x010(r3)
    LI      r2, _srm_crb_fixup_pd
    HW_ST/VQ r2, 0x018(r3)
    MOV     1, r2
    HW_ST/VQ r2, 0x020(r3)
    LI      r2, 32                      ; Map 32 pages (0x010000..0x04FFFF)
    HW_ST/VQ r2, 0x028(r3)
    LI      r2, SRM_RESIDENT_PA + SRM_VA_OFFSET
    HW_ST/VQ r2, 0x030(r3)
    LI      r2, SRM_RESIDENT_PA
    HW_ST/VQ r2, 0x038(r3)
    LI      r2, 32
    HW_ST/VQ r2, 0x040(r3)

    ; --- MEMDSC at 0x2700 ---
    ; Cluster 0: PFN 0..0x7F (0..1MB reserved for HWRPB/PAL/SRM/PT/bitmap)
    ; Cluster 1: PFN 0x80..(total_pages - 0x40) (free OS RAM >= 1MB, includes SRM_BOOTBLOCK_PA)
    ; Cluster 2: PFN (total_pages - 0x40)..(total_pages - 1) (64 reserved pages)
    LI      r3, HWRPB_PA + 0x0700
    MOV     3, r2
    HW_ST/VQ r2, 0x010(r3)
    ; Cluster 0 (+0x18)
    HW_ST/VQ r31, 0x018(r3)
    LI      r2, 0x80
    HW_ST/VQ r2, 0x020(r3)
    MOV     1, r2
    HW_ST/VQ r2, 0x048(r3)
    ; Cluster 1 (+0x50)
    HW_MFPR r4, PT_MEMSIZE
    SRL     r4, 13, r4
    LI      r2, 0x80
    LDA     r6, 0xC0(r31)               ; Reserve 0x80 (Cluster 0) + 0x40 (Cluster 2)
    SUBQ    r4, r6, r5
    HW_ST/VQ r2, 0x050(r3)
    HW_ST/VQ r5, 0x058(r3)
    HW_ST/VQ r5, 0x060(r3)
    LI      r2, SRM_MEM_BITMAP_PA + SRM_VA_OFFSET
    HW_ST/VQ r2, 0x068(r3)
    LI      r2, SRM_MEM_BITMAP_PA
    HW_ST/VQ r2, 0x070(r3)
    HW_ST/VQ r31, 0x080(r3)
    ; Cluster 2 (+0x88): 64 reserved pages at top of RAM (keeps Cluster 1 multiple of 64)
    SUBQ    r4, 0x40, r6
    HW_ST/VQ r6, 0x088(r3)
    MOV     0x40, r2
    HW_ST/VQ r2, 0x090(r3)
    MOV     1, r2
    HW_ST/VQ r2, 0x0B8(r3)

    ; Populate Cluster 1 all-1s bitmap at SRM_MEM_BITMAP_PA
    ADDQ    r5, 63, r6
    SRL     r6, 6, r6
    LI      r7, SRM_MEM_BITMAP_PA
    LI      r8, -1
    MOV     0, r9
2:
    BEQ     r6, 3f
    HW_ST/VQ r8, 0(r7)
    ADDQ    r9, r8, r9
    ADDQ    r7, 8, r7
    SUBQ    r6, 1, r6
    BR      r31, 2b
3:
    HW_ST/VQ r9, 0x078(r3)
    ADDQ    r3, 8, r4
    MOV     23, r5
    MOV     0, r6
4:
    HW_LD/VQ r7, 0(r4)
    ADDQ    r6, r7, r6
    ADDQ    r4, 8, r4
    SUBQ    r5, 1, r5
    BNE     r5, 4b
    HW_ST/VQ r6, 0x000(r3)

    ; --- DSRDB at 0x2900 ([AARM3] Ch. 26; Dynamic System Recognition) ---
    LI      r3, HWRPB_PA + 0x0900
    HW_LD/VQ r2, 0x08(r10)              ; smm (433, 500, 600)
    HW_ST/VQ r2, 0x000(r3)              ; smm
    LI      r2, 0x018
    HW_ST/VQ r2, 0x008(r3)              ; lurt_off
    LI      r2, 0x028
    HW_ST/VQ r2, 0x010(r3)              ; sysname_off
    HW_LD/VQ r2, 0x10(r10)              ; sysname_len (34 for *au, 33 for *a)
    HW_ST/VQ r2, 0x028(r3)              ; sysname length
    ; Copy 40-byte ASCII name into DSRDB + 0x030
    ADDQ    r10, 0x18, r4
    ADDQ    r3, 0x030, r5
    MOV     5, r6                       ; 5 quadwords (40 bytes)
6:
    HW_LD/VQ r7, 0(r4)
    HW_ST/VQ r7, 0(r5)
    ADDQ    r4, 8, r4
    ADDQ    r5, 8, r5
    SUBQ    r6, 1, r6
    BNE     r6, 6b

    ; --- ISACFG Table at 0x2A00 (HWRPB_CONFIG_OFF = HWRPB_PA + 0x0A00 = 0x2A00) ---
    ; Header (0x20 bytes): +0x10 = num_entries (4)
    ; Each entry is 0xC8 bytes: +0x00=entry_type(1), +0x08=slot, +0x10=dev(0),
    ; +0x20..0x48=iobase[0..5], +0x50..0x88=mem/rom, +0x90=enable(1),
    ; +0x98..0xA4=dmachan[0..3], +0xA8..0xB4=irq[0..3], +0xB8=handle
    LI      r3, HWRPB_PA + 0x0A00
    MOV     3, r2
    HW_ST/V r2, 0x010(r3)              ; num_entries = 3 (4 if FDC present)
    LI      r5, 0x8000000000000000      ; ISA_NOT_USED (64-bit)
    LI      r6, 0x80000000              ; ISA_NOT_USED (32-bit)
    ADDQ    r3, 0x020, r4
    ; Pre-fill all 6 entries' unused resource slots (+0x28..+0x88 = r5, +0x98..+0xB4 = r6)
    MOV     6, r7
7:
    MOV     13, r8
    ADDQ    r4, 0x028, r9
8:
    HW_ST/VQ r5, 0(r9)
    ADDQ    r9, 8, r9
    SUBQ    r8, 1, r8
    BNE     r8, 8b
    MOV     8, r8
    ADDQ    r4, 0x098, r9
9:
    HW_ST/V r6, 0(r9)
    ADDQ    r9, 4, r9
    SUBQ    r8, 1, r8
    BNE     r8, 9b
    ADDQ    r4, 0x0C8, r4
    SUBQ    r7, 1, r7
    BNE     r7, 7b

    ; Entry 0: COM1 (slot 0, iobase[0]=0x3F8, irq[0]=4)
    ADDQ    r3, 0x020, r4
    MOV     1, r2
    HW_ST/V r2, 0x000(r4)
    HW_ST/V r2, 0x090(r4)
    LI      r2, 0x3F8
    HW_ST/VQ r2, 0x020(r4)
    MOV     4, r2
    HW_ST/V r2, 0x0A8(r4)
    LI      r2, 0x00000000314D4F43      ; "COM1\0"
    HW_ST/VQ r2, 0x0B8(r4)
    ; Entry 1: COM2 (slot 1, iobase[0]=0x2F8, irq[0]=3)
    ADDQ    r4, 0x0C8, r4
    MOV     1, r2
    HW_ST/V r2, 0x000(r4)
    HW_ST/V r2, 0x008(r4)
    HW_ST/V r2, 0x090(r4)
    LI      r2, 0x2F8
    HW_ST/VQ r2, 0x020(r4)
    MOV     3, r2
    HW_ST/V r2, 0x0A8(r4)
    LI      r2, 0x00000000324D4F43      ; "COM2\0"
    HW_ST/VQ r2, 0x0B8(r4)
    ; Entry 2: LPT1 (slot 2, iobase[0]=0x378, irq[0]=7)
    ADDQ    r4, 0x0C8, r4
    MOV     1, r2
    HW_ST/V r2, 0x000(r4)
    MOV     2, r2
    HW_ST/V r2, 0x008(r4)
    MOV     1, r2
    HW_ST/V r2, 0x090(r4)
    LI      r2, 0x378
    HW_ST/VQ r2, 0x020(r4)
    MOV     7, r2
    HW_ST/V r2, 0x0A8(r4)
    LI      r2, 0x000000003154504C      ; "LPT1\0"
    HW_ST/VQ r2, 0x0B8(r4)
    ; Entry 3: FLOPPY (slot 3, iobase[0]=0x3F0, dmachan[0]=2, irq[0]=6) — only if FDC MSR != 0xFF
    LI      r8, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + 0x3F4
    LDBU    r9, 0(r8)
    CMPEQ   r9, 0xFF, r9
    BNE     r9, _isacfg_no_fd
    MOV     4, r2
    HW_ST/V r2, 0x010(r3)              ; num_entries = 4
    ADDQ    r4, 0x0C8, r4
    MOV     1, r2
    HW_ST/V r2, 0x000(r4)
    MOV     3, r2
    HW_ST/V r2, 0x008(r4)
    MOV     1, r2
    HW_ST/V r2, 0x090(r4)
    LI      r2, 0x3F0
    HW_ST/VQ r2, 0x020(r4)
    MOV     2, r2
    HW_ST/V r2, 0x098(r4)
    MOV     6, r2
    HW_ST/V r2, 0x0A8(r4)
    LI      r2, 0x00005950504F4C46      ; "FLOPPY\0\0"
    HW_ST/VQ r2, 0x0B8(r4)
_isacfg_no_fd:
    ; Append MOUSE & KBD entries when SRM graphics console is active
    LI      r11, SRM_STACK_PA
    HW_LD/VQ r9, 8(r11)
    BEQ     r9, _isacfg_no_kbd
    HW_LD/V r2, 0x010(r3)               ; current num_entries (3 or 4)
    ADDQ    r2, 2, r9
    HW_ST/V r9, 0x010(r3)
    ; Entry N: MOUSE (iobase=0x60, irq0=12, irq1=1)
    ADDQ    r4, 0x0C8, r4
    MOV     1, r9
    HW_ST/V r9, 0x000(r4)
    HW_ST/V r2, 0x008(r4)
    HW_ST/V r9, 0x090(r4)
    LI      r9, 0x60
    HW_ST/VQ r9, 0x020(r4)
    MOV     12, r9
    HW_ST/V r9, 0x0A8(r4)
    MOV     1, r9
    HW_ST/V r9, 0x0AC(r4)
    LI      r9, 0x0000004553554F4D      ; "MOUSE\0"
    HW_ST/VQ r9, 0x0B8(r4)
    ; Entry N+1: KBD (iobase=0x60, irq0=1)
    ADDQ    r4, 0x0C8, r4
    ADDQ    r2, 1, r2
    MOV     1, r9
    HW_ST/V r9, 0x000(r4)
    HW_ST/V r2, 0x008(r4)
    HW_ST/V r9, 0x090(r4)
    LI      r9, 0x60
    HW_ST/VQ r9, 0x020(r4)
    MOV     1, r9
    HW_ST/V r9, 0x0A8(r4)
    LI      r9, 0x000000000044424B      ; "KBD\0"
    HW_ST/VQ r9, 0x0B8(r4)
_isacfg_no_kbd:

    ; --- HWRPB Header Checksum ---
    MOV     r1, r4
    MOV     36, r5
    MOV     0, r6
5:
    HW_LD/VQ r7, 0(r4)
    ADDQ    r6, r7, r6
    ADDQ    r4, 8, r4
    SUBQ    r5, 1, r5
    BNE     r5, 5b
    HW_ST/VQ r6, HWRPB_CHKSUM(r1)
    MB
    RET     (ra)

    .align 3
miata_model_tab:
    ; Entry 0: 433au (64 bytes: cycle_freq, smm, sysname_len, 40-byte sysname)
    .quad 433000000, 433, 34
    .ascii "Digital Personal WorkStation 433au"
    .byte 0, 0, 0, 0, 0, 0
    ; Entry 1: 433a
    .quad 433000000, 433, 33
    .ascii "Digital Personal WorkStation 433a"
    .byte 0, 0, 0, 0, 0, 0, 0
    ; Entry 2: 500au
    .quad 500000000, 500, 34
    .ascii "Digital Personal WorkStation 500au"
    .byte 0, 0, 0, 0, 0, 0
    ; Entry 3: 500a
    .quad 500000000, 500, 33
    .ascii "Digital Personal WorkStation 500a"
    .byte 0, 0, 0, 0, 0, 0, 0
    ; Entry 4: 600au
    .quad 600000000, 600, 34
    .ascii "Digital Personal WorkStation 600au"
    .byte 0, 0, 0, 0, 0, 0
    ; Entry 5: 600a
    .quad 600000000, 600, 33
    .ascii "Digital Personal WorkStation 600a"
    .byte 0, 0, 0, 0, 0, 0, 0
