; resident_fw.S: Resident Low-RAM PALcode & SRM Console Image (Base PA 0x010000)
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
; Physical Resident Map (< 256 KB, safely outside OS kernel load range >= 2MB):
;   0x010000 .. 0x013FFF : Console & Bootstrap EV5 PALcode (16KB aligned)
;   0x014000 .. 0x017FFF : OSF/1 (Tru64/Digital UNIX/BSD/Linux) PALcode (16KB)
;   0x018000 .. 0x01DFFF : OpenVMS Alpha PALcode (16KB table + extended ops)
;   0x01E000 ..          : Resident SROM Bringup + SRM Console / CRB / ISP1020
; =============================================================================
; Intentionally Preserved Miata SRM/PALcode Quirks (OS-Expected Behavior):
;   1. Miata SCB PCI interrupt vector offset 0x900 + ((bit - 8) << 4) and
;      PCI Interrupt Line = bit - 8 (pal_osf1.S, pal_vms.S, entry_resident.S).
;   2. Unmodified PYXIS_INT_HILO / PYXIS_RT_COUNT handoff (entry_resident.S,
;      miata_hw.inc, alpha/miata/miata_io.c).
;   3. 1GB direct DMA window in Pyxis Window 1 (W1_BASE=0x40000001) with
;      Window 0 disabled (entry_resident.S).
;   4. HWRPB_CONFIG_OFF (0x0D0) storing physical address 0x2A00 rather than
;      an HWRPB-relative offset (entry_resident.S, alpha_pal_arch.inc).
;   5. HWRPB SYSVAR = 5 and CPU major type = 5 (EV5) instead of 7 (EV56)
;      (entry_resident.S).
;   6. Console PALcode implicitly switching to OpenVMS PALcode (PAL_VMS_BASE)
;      on non-zero MTPR_SCBB (pal_console.S).
;   7. Simulator hardware quirk: CIA_WIN_TBIA no-op in alpha/miata/miata_io.c.
; =============================================================================

    .include "../../../PALcode/include/ev5_ipr.inc"
    .include "../../../PALcode/include/alpha_pal_arch.inc"
    .include "../include/miata_hw.inc"

    .org SRM_RESIDENT_PA
    .include "../../../PALcode/src/pal_console.S"
    .include "../../../PALcode/src/pal_osf1.S"
    .include "../../../PALcode/include/pal_board_miata.inc"
    .include "../../../PALcode/src/pal_vms.S"
    .include "entry_resident.S"
    .include "../../../PALcode/src/srm_console.S"
