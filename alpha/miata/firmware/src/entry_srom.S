; entry_srom.S: SROM Bootstrap Loader Stub (0x400000..0x400FFF + Resident Image)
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
;            Handoff Parameters a0..a5")
;   [EV5HRM] Alpha 21164/21164A Microprocessor Hardware Reference Manual
;            (EC-QAEQB-TE), Sec. 2.5 ("HW_LD/HW_ST Physical Addressing in PAL")
; =============================================================================

    .org SRM_LOAD_PA                    ; 0x400000 firmware payload origin
_start:
    BR      r31, _srm_entry             ; Entry from ELF64 / ROM load at 0x400000
    NOP
    .asciz  "MIATA-433AU-CLEANROOM-SRM-V1"

; Expected return stub at 0x400240 (matches R26=0x400240 in simulator configs)
    .org SRM_LOAD_PA + 0x0240
_srm_ret_halt:
    CALL_PAL HALT

; Canonical Miata SRM/PAL entrypoint at 0x400250 (matches PC=0x400250 configs)
    .org SRM_LOAD_PA + 0x0250
_srm_entry:
    ; Relocate resident PALcode + SRM image down to 0x010000 (below 256KB) so OS
    ; kernels loaded >= 0x230000 (Digital UNIX, OpenBSD, Linux) never overwrite SRM.
    ; Preserves SROM parameters a0..a5 (r16..r21) cleanly across relocation.
    LI      r8, _resident_bin_start
    LI      r9, SRM_RESIDENT_PA
    LI      r10, _resident_bin_end
    SUBQ    r10, r8, r10
    ADDQ    r10, 7, r10
    SRL     r10, 3, r10                 ; Quadword count
1:
    BEQ     r10, 2f
    HW_LD/VQ r11, 0(r8)
    HW_ST/VQ r11, 0(r9)
    ADDQ    r8, 8, r8
    ADDQ    r9, 8, r9
    SUBQ    r10, 1, r10
    BR      r31, 1b
2:
    MB
    LI      r8, SRM_RESIDENT_PA         ; Enter con_reset at PA 0x010000 in PAL mode
    JMP     r31, (r8)

    .org SRM_LOAD_PA + 0x1000
_resident_bin_start:
    .incbin "../build/resident_fw.bin"
_resident_bin_end:
