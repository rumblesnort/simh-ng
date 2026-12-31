; alpha_pal_arch.inc: Alpha OSF/1, OpenVMS, & SRM Console Architecture Constants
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
;   [AARM3] Alpha Architecture Reference Manual, 3rd Edition (Sites & Witek,
;           Digital Press, EY-T132E-DP):
;           - Part I, Ch. 6 ("Common PALcode Architecture"): SWPPAL, HALT, IMB
;           - Part II-A, Ch. 2-5 ("OpenVMS Alpha Software"): PS, Stack Frame,
;             HWPCB, SCB Offsets, PTEs, CALL_PAL Summary
;           - Part II-B, Ch. 1-3 ("Tru64 UNIX / OSF/1 Alpha Software"): PS,
;             HWPCB, Exception Frame, entInt/entMM/entIF/entUna/entSys, KSEG
;           - Part III, Ch. 26 ("Console Interface Architecture"):
;             Sec. 26.1 (HWRPB, Slot, MEMDSC, CTB, CRB),
;             Sec. 26.2 (Console Callbacks PUTS/GETC/OPEN/CLOSE/READ/ENV),
;             Sec. 26.3 (Bootstrap & Bootblock Checksum)
;   [AAHBK3] Alpha Architecture Handbook v3 (EC-QD2KB-TE): Appendix B
; =============================================================================

; -----------------------------------------------------------------------------
; Page Size & Memory Management Constants ([AARM3] Part I Ch. 5 & Part II)
; -----------------------------------------------------------------------------
.equ ALPHA_PAGE_SHIFT,  13              ; 8 KB page (8192 bytes)
.equ ALPHA_PAGE_SIZE,   8192
.equ ALPHA_PAGE_MASK,   0x1FFF
.equ PTE_V_BIT,         0
.equ PTE_FOR_BIT,       1
.equ PTE_FOW_BIT,       2
.equ PTE_FOE_BIT,       3
.equ PTE_ASM_BIT,       4
.equ PTE_KRE_BIT,       8
.equ PTE_ERE_BIT,       9
.equ PTE_SRE_BIT,       10
.equ PTE_URE_BIT,       11
.equ PTE_KWE_BIT,       12
.equ PTE_EWE_BIT,       13
.equ PTE_SWE_BIT,       14
.equ PTE_UWE_BIT,       15

; -----------------------------------------------------------------------------
; PALcode Type Codes for CALL_PAL SWPPAL (a0) ([AARM3] Part I Sec. 6.5)
; -----------------------------------------------------------------------------
.equ PALTYPE_CONSOLE,   0
.equ PALTYPE_OPENVMS,   1               ; OpenVMS Alpha PALcode
.equ PALTYPE_OSF1,      2               ; Digital UNIX / Tru64 / BSD / Linux OSF/1 PALcode

; -----------------------------------------------------------------------------
; Tru64 UNIX / OSF/1 Interface Constants ([AARM3] Part II-B Ch. 1-3)
; -----------------------------------------------------------------------------
; OSF/1 Stack Frame pushed onto kernel stack (48 bytes = 6 quadwords):
;   +0x00: saved ps
;   +0x08: saved pc
;   +0x10: saved gp
;   +0x18: saved a0
;   +0x20: saved a1
;   +0x28: saved a2
.equ OSF_FRAME_SIZE,    48
.equ OSF_FRM_PS,        0x00
.equ OSF_FRM_PC,        0x08
.equ OSF_FRM_GP,        0x10
.equ OSF_FRM_A0,        0x18
.equ OSF_FRM_A1,        0x20
.equ OSF_FRM_A2,        0x28

; OSF/1 Hardware Process Control Block (HWPCB) ([AARM3] Part II-B Ch. 2.1):
;   +0x00: ksp (64-bit)
;   +0x08: usp (64-bit)
;   +0x10: ptbr (64-bit PFN)
;   +0x18: pcc (32-bit unsigned longword)
;   +0x1C: asn (32-bit unsigned longword)
;   +0x20: unique (64-bit)
;   +0x28: flags (64-bit; bit 0 = FEN, bit 63 = PME)
.equ OSF_PCB_KSP,       0x00
.equ OSF_PCB_USP,       0x08
.equ OSF_PCB_PTBR,      0x10
.equ OSF_PCB_PCC,       0x18
.equ OSF_PCB_ASN,       0x1C
.equ OSF_PCB_UNIQUE,    0x20
.equ OSF_PCB_FLAGS,     0x28

; OSF/1 wrent selector indices ([AARM3] Part II-B Ch. 3.2):
.equ OSF_WRENT_INT,     0               ; entInt
.equ OSF_WRENT_ARITH,   1               ; entArith
.equ OSF_WRENT_MM,      2               ; entMM
.equ OSF_WRENT_IF,      3               ; entIF
.equ OSF_WRENT_UNA,     4               ; entUna
.equ OSF_WRENT_SYS,     5               ; entSys

; OSF/1 entIF a0 codes:
.equ OSF_IF_BPT,        0
.equ OSF_IF_BUGCHK,     1
.equ OSF_IF_GENTRAP,    2
.equ OSF_IF_FEN,        3
.equ OSF_IF_OPCDEC,     4

; OSF/1 entInt a0 codes:
.equ OSF_INT_IPIR,      0
.equ OSF_INT_CLK,       1
.equ OSF_INT_MCRD,      2
.equ OSF_INT_IO,        3
.equ OSF_INT_PERF,      4

; OSF/1 entMM a1 (mmcsr) codes ([AARM3] Part II-B Sec. 3.3):
.equ OSF_MMCSR_TNV,     0
.equ OSF_MMCSR_ACV,     1
.equ OSF_MMCSR_FOR,     2
.equ OSF_MMCSR_FOE,     3
.equ OSF_MMCSR_FOW,     4

; -----------------------------------------------------------------------------
; OpenVMS Alpha Interface Constants ([AARM3] Part II-A Ch. 2-5)
; -----------------------------------------------------------------------------
; OpenVMS PS<63:0>:
;   <61:56> = SP align, <12:8> = IPL (0..31), <7> = VMM, <4:3> = CM (K/E/S/U),
;   <2> = IP, <1:0> = SW
.equ VMS_FRAME_SIZE,    64              ; 8 quadwords: R2..R7, PC, PS
.equ VMS_FRM_R2,        0x00
.equ VMS_FRM_R3,        0x08
.equ VMS_FRM_R4,        0x10
.equ VMS_FRM_R5,        0x18
.equ VMS_FRM_R6,        0x20
.equ VMS_FRM_R7,        0x28
.equ VMS_FRM_PC,        0x30
.equ VMS_FRM_PS,        0x38

; OpenVMS HWPCB ([AARM3] Part II-A Sec. 4.1):
.equ VMS_PCB_KSP,       0x00
.equ VMS_PCB_ESP,       0x08
.equ VMS_PCB_SSP,       0x10
.equ VMS_PCB_USP,       0x18
.equ VMS_PCB_PTBR,      0x20
.equ VMS_PCB_ASN,       0x28
.equ VMS_PCB_ASTSR_EN,  0x30            ; ASTEN<3:0> at +0x30, ASTSR<7:4> per [AARM3] Sec. 4.1
.equ VMS_PCB_FEN,       0x38            ; bit 0 = FEN, bit 63 = PME
.equ VMS_PCB_CC,        0x40
.equ VMS_PCB_UNQ,       0x48

; OpenVMS SCB Offsets ([AARM3] Part II-A Sec. 5.3):
.equ SCB_FDIS,          0x010
.equ SCB_ACV,           0x080
.equ SCB_TNV,           0x090
.equ SCB_FOR,           0x0A0
.equ SCB_FOW,           0x0B0
.equ SCB_FOE,           0x0C0
.equ SCB_ARITH,         0x200
.equ SCB_KAST,          0x240
.equ SCB_EAST,          0x250
.equ SCB_SAST,          0x260
.equ SCB_UAST,          0x270
.equ SCB_ALIGN,         0x280
.equ SCB_BPT,           0x400
.equ SCB_BUG,           0x410
.equ SCB_RSVI,          0x420
.equ SCB_RSVO,          0x430
.equ SCB_GENTRAP,       0x440
.equ SCB_CHMK,          0x480
.equ SCB_CHME,          0x490
.equ SCB_CHMS,          0x4A0
.equ SCB_CHMU,          0x4B0
.equ SCB_SISR0,         0x500
.equ SCB_CLOCK,         0x600
.equ SCB_IPIR,          0x610
.equ SCB_MCHK,          0x670
.equ SCB_CON_RX,        0x680           ; Console Terminal Receive Interrupt
.equ SCB_CON_TX,        0x690           ; Console Terminal Transmit Interrupt
.equ SCB_IO,            0x800

; -----------------------------------------------------------------------------
; Console Interface Architecture: HWRPB & SRM Boot Layouts
; Source: [AARM3] Part III, Ch. 26, Sec. 26.1 - 26.3
; -----------------------------------------------------------------------------
.equ HWRPB_PA,          0x002000        ; Physical base address of HWRPB (8KB aligned)
.equ HWRPB_VA,          0x10000000      ; Canonical SRM bootstrap virtual HWRPB address
.equ SRM_VA_OFFSET,     0x10000000      ; VA = PA + SRM_VA_OFFSET for resident SRM/PAL
.equ SRM_RESIDENT_PA,   0x010000        ; Resident PALcode + SRM base (< 256KB, safe from OS kernels)
.equ SRM_STACK_PA,      0x038000        ; SRM firmware bootstrap stack top (32KB stack)
.equ SRM_BOOTPT_PA,     0x040000        ; Initial 3-level SRM bootstrap page tables (40KB)
.equ SRM_L2_LOW_PA,     0x042000
.equ SRM_L3_LOW_PA,     0x044000
.equ SRM_L3_HWRPB_PA,   0x046000
.equ SRM_L3_BOOT_PA,    0x048000
.equ SRM_MEM_BITMAP_PA, 0x060000        ; Physical page allocation bitmap for Cluster 1
.equ SRM_BOOTBLOCK_PA,  0x100000        ; Secondary bootstrap load staging area (1MB..2MB)
.equ SRM_BOOTPT_HI_PA,  0x3798000       ; Relocated high PTBR when >= 64MB RAM
.equ SRM_LOAD_PA,       0x400000        ; SROM initial load & entry origin (relocates to 0x010000)
.equ SRM_BOOT_TARGET,   0x20000000      ; SRM secondary bootstrap load address (512MB VA)

; HWRPB Header Field Offsets ([AARM3] Ch. 26, Sec. 26.1, Table 26-1):
.equ HWRPB_PHYS,        0x000           ; Self physical address
.equ HWRPB_IDENT,       0x008           ; "HWRPB\0\0\0" (0x0000004250525748)
.equ HWRPB_REVISION,    0x010           ; Architected HWRPB revision (7)
.equ HWRPB_SIZE,        0x018           ; Total HWRPB size in bytes
.equ HWRPB_CPUID,       0x020           ; Primary CPU ID (0)
.equ HWRPB_PAGESIZE,    0x028           ; Page size (8192)
.equ HWRPB_PA_BITS,     0x030           ; Physical address bits (40)
.equ HWRPB_MAX_ASN,     0x038           ; Max ASN (127 on EV5)
.equ HWRPB_SSN,         0x040           ; System Serial Number (16 bytes)
.equ HWRPB_SYSTYPE,     0x050           ; System Type = 30 (ST_DEC_MIATA / PWS 433au)
.equ HWRPB_SYSVAR,      0x058           ; System Variation
.equ HWRPB_SYSREV,      0x060           ; System Revision
.equ HWRPB_INTR_FREQ,   0x068           ; Interval clock freq * 4096 (1024 * 4096 = 0x400000)
.equ HWRPB_CYCLE_FREQ,  0x070           ; CPU cycle counter frequency (433,000,000 Hz)
.equ HWRPB_VPTB,        0x078           ; Virtual Page Table Base
.equ HWRPB_RSVD_ARCH,   0x080           ; Reserved for architecture
.equ HWRPB_TBHB_OFF,    0x088           ; Translation Buffer Hint Block offset
.equ HWRPB_NUM_CPU,     0x090           ; Number of per-CPU slots (1)
.equ HWRPB_CPU_SZ,      0x098           ; Size of per-CPU slot (512)
.equ HWRPB_CPU_OFF,     0x0A0           ; Offset to per-CPU slot array
.equ HWRPB_N_CTB,       0x0A8           ; Number of CTBs (1)
.equ HWRPB_CTB_SZ,      0x0B0           ; CTB size (256)
.equ HWRPB_CTB_OFF,     0x0B8           ; Offset to CTB table
.equ HWRPB_CRB_OFF,     0x0C0           ; Offset to CRB
.equ HWRPB_MDT_OFF,     0x0C8           ; Offset to MEMDSC
.equ HWRPB_CONFIG_OFF,  0x0D0           ; Offset to Config block (INTENTIONAL QUIRK: DU40E/Tru64 read as PA)
.equ HWRPB_FRU_OFF,     0x0D8           ; Offset to FRU table (0)
.equ HWRPB_SAVE_VA,     0x0E0           ; Save Term routine VA
.equ HWRPB_SAVE_VAL,    0x0E8
.equ HWRPB_REST_VA,     0x0F0           ; Restore Term routine VA
.equ HWRPB_REST_VAL,    0x0F8
.equ HWRPB_INIT_VA,     0x100           ; CPU Restart routine VA
.equ HWRPB_INIT_VAL,    0x108
.equ HWRPB_RSVD_SW,     0x110           ; Reserved for system software
.equ HWRPB_RSVD_HW,     0x118           ; Reserved for hardware
.equ HWRPB_CHKSUM,      0x120           ; Quadword checksum of offsets 0x000..0x118
.equ HWRPB_RXRDY,       0x128           ; Console receive ready bitmask
.equ HWRPB_TXRDY,       0x130           ; Console transmit ready bitmask
.equ HWRPB_DSRDB_OFF,   0x138           ; Offset to Dynamic System Recognition block

; System Type & Variation for Digital PWS 433au (Miata)
.equ ST_DEC_MIATA,      30              ; Alpha Miata system type ([AARM3] / Tru64 / BSD rpb.h)
.equ MIATA_CPU_EV56,    7               ; EV56 (21164A) CPU major type ([EV5HRM] / rpb.h)

; Standard SRM Console Callback Opcodes ([AARM3] Ch. 26, Sec. 26.2, Table 26-2):
.equ CCB_GETC,          0x01
.equ CCB_PUTS,          0x02
.equ CCB_RESET_TERM,    0x03
.equ CCB_SET_TERM_INT,  0x04
.equ CCB_SET_TERM_CTL,  0x05
.equ CCB_PROCESS_KEY,   0x06
.equ CCB_OPEN,          0x10
.equ CCB_CLOSE,         0x11
.equ CCB_IOCTL,         0x12
.equ CCB_READ,          0x13
.equ CCB_WRITE,         0x14
.equ CCB_SET_ENV,       0x20
.equ CCB_RESET_ENV,     0x21
.equ CCB_GET_ENV,       0x22
.equ CCB_SAVE_ENV,      0x23
.equ CCB_PSWITCH,       0x30

; Standard SRM Environment Variable IDs ([AARM3] Ch. 26, Sec. 26.2.4):
.equ ENV_AUTO_ACTION,   0x01
.equ ENV_BOOT_DEV,      0x02
.equ ENV_BOOTDEF_DEV,   0x03
.equ ENV_BOOTED_DEV,    0x04
.equ ENV_BOOT_FILE,     0x05
.equ ENV_BOOTED_FILE,   0x06
.equ ENV_BOOT_OSFLAGS,  0x07
.equ ENV_BOOTED_OSFLAGS,0x08
.equ ENV_BOOT_RESET,    0x09
.equ ENV_CONSOLE,       0x0F
.equ ENV_CONSOLE_MODE,  0x12            ; "serial" or "graphics"

; SRM CTB Format 4 Constants ([AARM3] Ch. 26, Sec. 26.1.3):
.equ CTB_TYPE4,         4               ; Format 4 workstation/serial CTB
.equ CTB_PRINTERPORT,   2               ; Serial console (COM1 / ACE0)
.equ CTB_GRAPHICS,      3               ; Graphics framebuffer + keyboard console
.equ CTB_TURBOSLOT_PCI, 3               ; PCI bus type in ctb_turboslot<23:16>
