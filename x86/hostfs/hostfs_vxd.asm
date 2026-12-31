; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; hostfs_vxd.asm: Clean-room 32-bit Ring-0 Windows 95 VxD (HOSTFS.VXD) for
; the SIMH x86 paravirtual HostFS device (x86_hostfs.c).
;
; Why this VxD exists:
;   In Windows 95, IFSMGR.VXD routes real-mode DOS network redirectors
;   (HOSTFS.COM, INT 2Fh AX=11xxh) through its SFN-only 8.3 fallback and
;   never reflects INT 21h AX=71xxh Long File Name calls down to real mode.
;   HOSTFS.VXD hooks:
;     1. VWIN32_Int21Dispatch (Win32 service 0x002A0010, called by KERNEL32.DLL
;        for all Win32 file/LFN APIs: Explorer, Notepad, File Open/Save dialogs)
;     2. VMM V86 INT 21h chain (Hook_V86_Int_Chain 0x21, for Windows 95 MS-DOS
;        Prompt boxes running COMMAND.COM DIR/COPY/TYPE with LFN)
;   All non-71xxh calls skip the paravirtual I/O port in 2 instructions.
;   INT 21h AX=716Ch (Open/Create) bridges through VWIN32's native handler using
;   a deterministic 8.3 alias in low-memory scratch so Windows 95 allocates
;   genuine native Win32/SFT file handles while preserving full host LFNs.
;
; Build:
;   nasm -f elf32 -Werror hostfs_vxd.asm -o build/hostfs_vxd.o
;   python3 mk_vxd.py build/hostfs_vxd.o build/hostfs.vxd
;
; References:
;   - [WIN95-DDK] Windows 95 DDK VMM.INC & VWIN32.INC (DDB, Client_Reg_Struc,
;                 Get_DDB, Hook_V86_Int_Chain, Win32 service tables)
;   - [W95-SECR]  M. Pietrek, "Windows 95 System Programming Secrets" (1995):
;                 KERNEL32 -> VxDCall -> VWIN32_Int21Dispatch (0x002A0010)

        bits 32

HOSTFS_PORT_ARG     equ 0x5640      ; W (32-bit): linear ptr to call arg block
HOSTFS_PORT_MAGIC   equ 0x5640      ; R (16-bit): 0x4846 ("HF") when attached
HOSTFS_PORT_CMD     equ 0x5646      ; W/R (8-bit): doorbell cmd & result
HOSTFS_MAGIC        equ 0x4846

HOSTFS_CMD_VXD_INIT equ 0x03
HOSTFS_CMD_VXD_W32  equ 0x04
HOSTFS_CMD_VXD_V86  equ 0x05

; VMM control messages ([WIN95-DDK] VMM.INC)
MSG_DEVICE_INIT         equ 0x0001
MSG_INIT_COMPLETE       equ 0x0002
MSG_SYS_DYNAMIC_INIT    equ 0x001B

; VMM VxD service IDs ([WIN95-DDK] VMM.INC)
SVC_VMM_HOOK_V86_INT    equ 0x00010041
SVC_VMM_GET_DDB         equ 0x00010146
VWIN32_DEVICE_ID        equ 0x002A
VWIN32_INT21_ORDINAL    equ 0x10

; Client_Reg_Struc offsets ([WIN95-DDK] VMM.INC)
CRS_EDI                 equ 0x00
CRS_ESI                 equ 0x04
CRS_EBX                 equ 0x10
CRS_EDX                 equ 0x14
CRS_ECX                 equ 0x18
CRS_EAX                 equ 0x1C
CRS_EFLAGS              equ 0x2C

        section .text
        align 4

; -------------------------------------------------------------------------
; VxD Device Control Procedure (EAX = VMM control message)
; Must return CF=0 on success.
; -------------------------------------------------------------------------
hostfs_control:
        cmp  eax, MSG_INIT_COMPLETE
        je   .do_init
        cmp  eax, MSG_SYS_DYNAMIC_INIT
        je   .do_init
        clc
        ret

.do_init:
        push ebx
        push esi
        push edi
        push edx

        cmp  byte [vxd_hooked], 0
        jne  .init_ok

        ; Verify SIMH HostFS device is attached
        mov  dx, HOSTFS_PORT_MAGIC
        in   ax, dx
        cmp  ax, HOSTFS_MAGIC
        jne  .init_ok

        ; Locate VWIN32 DDB (VMM Get_DDB: EAX=0x002A, EDI=0 -> ECX=DDB)
        mov  eax, VWIN32_DEVICE_ID
        xor  edi, edi
        int  0x20
        dd   SVC_VMM_GET_DDB
        mov  [vxd_vwin32_ddb], ecx
        test ecx, ecx
        jz   .init_ok

        ; Hook VWIN32_Int21Dispatch in VWIN32 DDB_Win32_Service_Table[0x10]
        mov  eax, [ecx + 0x38]      ; DDB_Win32_Service_Table
        test eax, eax
        jz   .init_ok
        cmp  dword [eax], VWIN32_INT21_ORDINAL + 1
        jb   .init_ok
        mov  edx, [eax + 8 + VWIN32_INT21_ORDINAL * 8]
        mov  [orig_w32_int21], edx
        mov  dword [eax + 8 + VWIN32_INT21_ORDINAL * 8], hostfs_w32_int21

        ; Hook V86 INT 21h chain for Windows 95 MS-DOS Prompt boxes
        mov  eax, 0x21
        mov  esi, hostfs_v86_int21
        int  0x20
        dd   SVC_VMM_HOOK_V86_INT

        mov  byte [vxd_hooked], 1

        ; Notify SIMH HostFS that Ring-0 Win95 LFN hooks are live
        mov  dword [vxd_init_msg], MSG_INIT_COMPLETE
        mov  eax, vxd_init_blk
        mov  dx, HOSTFS_PORT_ARG
        out  dx, eax
        mov  al, HOSTFS_CMD_VXD_INIT
        mov  dx, HOSTFS_PORT_CMD
        out  dx, al
        in   al, dx
        mov  [hostfs_drive_1], al

.init_ok:
        pop  edx
        pop  edi
        pop  esi
        pop  ebx
        clc
        ret

; -------------------------------------------------------------------------
; Hook for VWIN32_Int21Dispatch (Win32 Service 0x002A0010, __cdecl, cArgs=2)
; Stack on entry:
;   [esp+0]  VMM return address
;   [esp+4]  a0 = Client_Reg_Struc * (CRS)
;   [esp+8]  a1 = hVM
;   [esp+12] a2 = INT 21h AX function code
;   [esp+16] a3 = INT 21h ECX argument
; -------------------------------------------------------------------------
        align 4
hostfs_w32_int21:
        cmp  byte [esp + 13], 0x71  ; Fast path: intercept AX=71xxh LFN calls
        je   .enter_simh
        cmp  byte [vxd_has_err], 0  ; Also intercept AH=59h right after our LFN error
        je   .fast_chain
        cmp  byte [esp + 13], 0x59
        je   .enter_simh
        mov  byte [vxd_has_err], 0
        jmp  dword [orig_w32_int21]

.enter_simh:
        sub  esp, 4                 ; [esp+36] = scratch_lin output slot from SIMH
        pushfd                      ; [esp+32] = EFLAGS
        pushad                      ; [esp+0..28] = EDI,ESI,EBP,ESP,EBX,EDX,ECX,EAX
                                    ; [esp+40] = VMM retaddr, [esp+44..56] = a0..a3
        mov  eax, esp
        mov  dx, HOSTFS_PORT_ARG
        out  dx, eax
        mov  al, HOSTFS_CMD_VXD_W32
        mov  dx, HOSTFS_PORT_CMD
        out  dx, al
        in   al, dx
        cmp  al, 1
        je   .handled_ok
        cmp  al, 4
        je   .handled_err
        cmp  al, 2
        je   .bridge
        cmp  al, 3
        je   .bridge

        ; AL == 0: not our drive, chain to original VWIN32_Int21Dispatch
        mov  byte [vxd_has_err], 0
        popad
        popfd
        lea  esp, [esp + 4]
.fast_chain:
        jmp  dword [orig_w32_int21]

.handled_err:
        mov  byte [vxd_has_err], 1
        jmp  short .handled_ret

.handled_ok:
        mov  byte [vxd_has_err], 0

.handled_ret:
        ; SIMH populated CRS + st[7] (return EAX) + st[8] (EFLAGS.CF)
        popad
        popfd
        lea  esp, [esp + 4]         ; LEA preserves EFLAGS.CF!
        ret

.bridge:
        ; 716Ch Open/Create bridge (ABI-agnostic & reentrant):
        ; SIMH wrote deterministic 8.3 alias into low-memory scratch and put its
        ; linear pointer in [esp+36]. AL == 2 (open/trunc) or 3 (created).
        movzx eax, al               ; EAX = bridge mode (2 or 3)
        mov  edx, [esp + 36]        ; EDX = scratch_lin
        mov  ebp, [esp + 44]        ; EBP = a0 (CRS)
        push eax                    ; [saved+12] bridge mode
        push ebp                    ; [saved+8]  CRS
        push dword [ebp + CRS_ESI]  ; [saved+4]  original Client_ESI
        push dword [ebp + CRS_EDX]  ; [saved+0]  original Client_EDX

        ; Substitute 8.3 alias path in Client_ESI; if created, open existing (DX=1)
        mov  [ebp + CRS_ESI], edx
        cmp  al, 3
        jne  .bridge_call
        mov  word [ebp + CRS_EDX], 0x0001

.bridge_call:
        ; Save ESP in reentrant table so both cdecl (ret) and stdcall (ret N) work
        mov  eax, [bridge_depth]
        mov  [bridge_esp_tab + eax * 4], esp
        inc  dword [bridge_depth]

        ; Push (a0, a1, a2, a3); 4 saved pushes shifted a0..a3 from +44..+56 to +60..+72
        push dword [esp + 72]       ; a3
        push dword [esp + 72]       ; a2 (0x716C)
        push dword [esp + 72]       ; a1 (hVM)
        push dword [esp + 72]       ; a0 (CRS)

        ; Restore exact Ring-0 entry registers before calling orig_w32_int21
        ; (pushad frame is now at esp + 32: 16 saved + 16 pushed args)
        mov  edi, [esp + 32 + 0]
        mov  esi, [esp + 32 + 4]
        mov  ebp, [esp + 32 + 8]
        mov  ebx, [esp + 32 + 16]
        mov  edx, [esp + 32 + 20]
        mov  ecx, [esp + 32 + 24]
        mov  eax, [esp + 32 + 28]
        call dword [orig_w32_int21]

        ; Restore exact pre-push ESP regardless of orig_w32_int21 ret N convention
        dec  dword [bridge_depth]
        mov  edx, [bridge_depth]
        mov  esp, [bridge_esp_tab + edx * 4]

        ; Restore caller's original Client_ESI and Client_EDX
        pop  edx                    ; original Client_EDX
        pop  edi                    ; original Client_ESI
        pop  esi                    ; CRS
        pop  ecx                    ; bridge mode (2 or 3)
        mov  [esi + CRS_EDX], edx
        mov  [esi + CRS_ESI], edi

        ; If we newly created the host LFN and open succeeded (CF=0), set CX=2
        cmp  cl, 3
        jne  .bridge_ret
        test dword [esi + CRS_EFLAGS], 1
        jnz  .bridge_ret
        mov  word [esi + CRS_ECX], 0x0002

.bridge_ret:
        mov  [esp + 28], eax        ; return orig_w32_int21 EAX through popad
        and  dword [esp + 32], 0xFFFFFFFE
        mov  edx, [esi + CRS_EFLAGS]
        and  edx, 1
        or   [esp + 32], edx        ; propagate orig_w32_int21 CF through popfd
        popad
        popfd
        lea  esp, [esp + 4]         ; LEA preserves EFLAGS.CF!
        ret

; -------------------------------------------------------------------------
; VMM V86 INT 21h Hook (for Windows 95 MS-DOS Prompt boxes)
; Input:  EAX = 0x21, EBX = hVM, EBP = Client_Reg_Struc * (CRS)
; Output: CF = 0 if handled, CF = 1 to chain to next V86 INT 21h handler
; -------------------------------------------------------------------------
        align 4
hostfs_v86_int21:
        cmp  byte [ebp + CRS_EAX + 1], 0x71
        jne  .v86_chain

        push eax
        push edx
        mov  eax, ebp
        mov  dx, HOSTFS_PORT_ARG
        out  dx, eax
        mov  al, HOSTFS_CMD_VXD_V86
        mov  dx, HOSTFS_PORT_CMD
        out  dx, al
        in   al, dx
        test al, al
        pop  edx
        pop  eax
        jz   .v86_chain
        clc                         ; handled cleanly
        ret

.v86_chain:
        stc                         ; chain to VMM / IFSMGR
        ret

        section .data
        align 4

; -------------------------------------------------------------------------
; Windows 95 VxD Device Descriptor Block (80 bytes, [WIN95-DDK] VMM.INC)
; -------------------------------------------------------------------------
global HOSTFS_DDB
HOSTFS_DDB:
        dd 0                        ; 0x00 DDB_Next
        dw 0x0400                   ; 0x04 DDB_SDK_Version (Windows 95 / 4.00)
        dw 0x0000                   ; 0x06 DDB_Req_Device_Number (Undefined_Device_ID)
        db 1                        ; 0x08 DDB_Dev_Major_Version
        db 0                        ; 0x09 DDB_Dev_Minor_Version
        dw 0                        ; 0x0A DDB_Flags
        db 'HOSTFS  '               ; 0x0C DDB_Name (8 bytes, space padded)
        dd 0x80000000               ; 0x14 DDB_Init_Order (UNDEFINED_INIT_ORDER)
        dd hostfs_control           ; 0x18 DDB_Control_Proc
        dd 0                        ; 0x1C DDB_V86_API_Proc
        dd 0                        ; 0x20 DDB_PM_API_Proc
        dd 0                        ; 0x24 DDB_V86_API_CSIP
        dd 0                        ; 0x28 DDB_PM_API_CSIP
        dd 0                        ; 0x2C DDB_Reference_Data
        dd 0                        ; 0x30 DDB_Service_Table_Ptr
        dd 0                        ; 0x34 DDB_Service_Table_Size
        dd 0                        ; 0x38 DDB_Win32_Service_Table
        dd 0x50726576               ; 0x3C DDB_Prev (MASM 'Prev')
        dd 0x00000050               ; 0x40 DDB_Size (80 bytes)
        dd 0x52737631               ; 0x44 DDB_Reserved1 (MASM 'Rsv1')
        dd 0x52737632               ; 0x48 DDB_Reserved2 (MASM 'Rsv2')
        dd 0x52737633               ; 0x4C DDB_Reserved3 (MASM 'Rsv3')

orig_w32_int21: dd 0
hostfs_drive_1: db 0
vxd_hooked:     db 0
vxd_has_err:    db 0
                db 0

vxd_init_blk:
vxd_init_msg:   dd 0
vxd_ifs_ver:    dd 0
vxd_vwin32_ddb: dd 0

bridge_depth:   dd 0
bridge_esp_tab: times 16 dd 0
