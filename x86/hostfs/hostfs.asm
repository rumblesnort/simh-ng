; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; hostfs.asm: Clean-room DOS/Windows 95 Network Redirector & Long File Name
; TSR (HOSTFS.COM) for the SIMH x86 paravirtual HostFS device (x86_hostfs.c).
;
; Architecture:
;   - Hooks INT 2Fh (AX=11xxh DOS Network Redirector) and INT 21h
;     (AX=71xxh Windows 95 / MS-DOS 7.1 Long File Name API).
;   - Passes caller register stack frame (SS:SP) to SIMH HostFS via I/O ports
;     0x5640..0x5647; non-HostFS drives chain transparently to prior handlers.
;   - Bridges INT 21h AX=716Ch (LFN Extended Open/Create) through DOS
;     INT 21h AX=6C00h using a deterministic 8.3 alias so DOS allocates a
;     native PSP file handle and SFT entry while host files preserve full LFN.
;
; Usage:
;   HOSTFS.COM [X:]    (mounts host directory on drive X:, default Z: or
;                       highest free drive below LASTDRIVE)
;
; Build:
;   nasm -f bin hostfs.asm -o hostfs.com
;
; References:
;   - [RBIL]      Ralf Brown's Interrupt List: INT 2Fh AX=11xxh, INT 21h AX=71xxh
;   - [UNDOC-DOS] Schulman et al., "Undocumented DOS" (2nd ed.): LoL, CDS, SDA

        bits 16
        org  0x100

HOSTFS_PORT_MAGIC  equ 0x5640
HOSTFS_PORT_SEG    equ 0x5642
HOSTFS_PORT_OFF    equ 0x5644
HOSTFS_PORT_CMD    equ 0x5646
HOSTFS_MAGIC       equ 0x4846

HOSTFS_CMD_INIT    equ 0x00
HOSTFS_CMD_INT2F   equ 0x01
HOSTFS_CMD_INT21   equ 0x02

CDS_ENTRY_SIZE     equ 88
CDS_FLAGS_NETVAL   equ 0xC000       ; CDS_NETWORK (0x8000) | CDS_VALID (0x4000)

start:
        jmp  init

; =========================================================================
; Resident Data & Handlers (kept tiny: ~350 bytes total)
; =========================================================================

old_int2f:      dd 0
old_int21:      dd 0
lfn_scratch:    times 260 db 0

; INT 2Fh AX=11xxh DOS Network Redirector handler
int2f_handler:
        cmp  ah, 0x11
        jne  .chain
        pusha                       ; pushes AX,CX,DX,BX,SP,BP,SI,DI
        push ds
        push es
        mov  dx, HOSTFS_PORT_SEG
        mov  ax, ss
        out  dx, ax
        mov  dx, HOSTFS_PORT_OFF
        mov  ax, sp
        out  dx, ax
        mov  dx, HOSTFS_PORT_CMD
        mov  al, HOSTFS_CMD_INT2F
        out  dx, al
        in   al, dx
        test al, al
        pop  es
        pop  ds
        popa
        jz   .chain
        iret
.chain:
        jmp  far [cs:old_int2f]

; INT 21h AX=71xxh Windows 95 / MS-DOS 7.1 Long File Name handler
int21_handler:
        cmp  ah, 0x71
        jne  .chain
        pusha
        push ds
        push es
        mov  dx, HOSTFS_PORT_SEG
        mov  ax, ss
        out  dx, ax
        mov  dx, HOSTFS_PORT_OFF
        mov  ax, sp
        out  dx, ax
        mov  dx, HOSTFS_PORT_CMD
        mov  al, HOSTFS_CMD_INT21
        out  dx, al
        in   al, dx
        cmp  al, 1
        je   .done
        cmp  al, 2
        je   .bridge_open
        cmp  al, 3
        je   .bridge_created
        ; AL == 0 -> not our drive, chain to previous INT 21h handler
        pop  es
        pop  ds
        popa
.chain:
        jmp  far [cs:old_int21]

.bridge_created:
        mov  bp, sp
        mov  word [bp+14], 0x0001   ; DX = open existing (LFN already created on host)
        mov  bl, 1                  ; override returned CX = 2 (created)
        jmp  short .do_bridge

.bridge_open:
        mov  bp, sp
        xor  bl, bl

.do_bridge:
        push bx                     ; save override flag
        push bp                     ; save frame pointer
        mov  ax, cs
        mov  ds, ax
        mov  si, lfn_scratch        ; DS:SI = deterministic 8.3 alias path
        mov  bx, [bp+12]            ; caller open mode
        and  bx, 0x6077             ; keep DOS 6C00h-valid mode/sharing/commit bits
        mov  cx, [bp+16]            ; caller file attributes
        mov  dx, [bp+14]            ; open/replace action
        mov  ax, 0x6C00             ; DOS Extended Open/Create
        sti
        pushf
        call far [cs:old_int21]
        pop  bp                     ; POP preserves CF
        pop  bx
        jc   .bridge_err
        mov  [bp+18], ax            ; return native DOS handle in AX
        test bl, bl
        jz   .keep_cx
        mov  cx, 2                  ; action taken = 2 (created)
.keep_cx:
        mov  [bp+16], cx            ; return action in CX
        and  word [bp+24], 0xFFFE   ; clear CF in caller FLAGS
        jmp  short .done

.bridge_err:
        mov  [bp+18], ax            ; return DOS error in AX
        or   word [bp+24], 0x0001   ; set CF in caller FLAGS

.done:
        pop  es
        pop  ds
        popa
        iret

resident_end:

; =========================================================================
; Non-Resident Installer (discarded after INT 21h AH=31h TSR)
; =========================================================================

init:
        ; 1. Probe SIMH HostFS paravirtual device
        mov  dx, HOSTFS_PORT_MAGIC
        in   ax, dx
        cmp  ax, HOSTFS_MAGIC
        je   .dev_ok
        mov  dx, msg_no_dev
        jmp  .fail

.dev_ok:
        ; 2. Parse optional drive letter from PSP command tail (0x80)
        mov  byte [req_explicit], 0
        mov  byte [req_drive], 25   ; default 'Z'
        mov  cl, [0x80]
        xor  ch, ch
        mov  si, 0x81
.skip_sp:
        jcxz .args_done
        mov  al, [si]
        cmp  al, ' '
        je   .next_arg
        cmp  al, 9
        je   .next_arg
        ; Uppercase letter check
        cmp  al, 'a'
        jb   .chk_upper
        cmp  al, 'z'
        ja   .args_done
        sub  al, 32
.chk_upper:
        cmp  al, 'A'
        jb   .args_done
        cmp  al, 'Z'
        ja   .args_done
        sub  al, 'A'
        mov  [req_drive], al
        mov  byte [req_explicit], 1
        jmp  short .args_done
.next_arg:
        inc  si
        dec  cx
        jmp  short .skip_sp
.args_done:

        ; 3. Query DOS version (require DOS 4.0+)
        mov  ah, 0x30
        int  0x21
        mov  [init_dos_maj], al
        mov  [init_dos_min], ah
        cmp  al, 4
        jae  .dos_ok
        mov  dx, msg_old_dos
        jmp  .fail

.dos_ok:
        ; 4. Query List of Lists (INT 21h AH=52h -> ES:BX)
        ; [RBIL] LoL+0x16 = CDS far ptr, LoL+0x20 = block dev count, LoL+0x21 = LASTDRIVE
        mov  ah, 0x52
        int  0x21
        mov  al, [es:bx+0x21]       ; LASTDRIVE count (1..26)
        mov  [lastdrive], al
        mov  ax, [es:bx+0x16]       ; CDS far offset
        mov  [cds_base_off], ax
        mov  ax, [es:bx+0x18]       ; CDS far segment
        mov  [cds_base_seg], ax

        ; Select drive slot
        mov  al, [req_drive]
        cmp  al, [lastdrive]
        jb   .check_slot
        cmp  byte [req_explicit], 0
        je   .auto_pick
        mov  dx, msg_lastdrv
        jmp  .fail

.auto_pick:
        ; Pick highest unused CDS slot from (lastdrive-1) down to C: (2)
        mov  al, [lastdrive]
        dec  al
.auto_loop:
        cmp  al, 2
        jb   .no_free
        call get_cds_ptr            ; ES:DI = CDS[AL]
        test word [es:di+0x43], 0xC000
        jz   .slot_chosen
        dec  al
        jmp  short .auto_loop
.no_free:
        mov  dx, msg_no_slot
        jmp  .fail

.check_slot:
        call get_cds_ptr            ; ES:DI = CDS[AL]
        test word [es:di+0x43], 0xC000
        jz   .slot_chosen
        ; If default Z: is already occupied, try auto_pick
        cmp  byte [req_explicit], 0
        je   .auto_pick
        mov  dx, msg_in_use
        jmp  .fail

.slot_chosen:
        mov  [init_drive], al
        mov  [init_cds_seg], es
        mov  [init_cds_off], di

        ; 5. Initialize CDS[drive] as valid network redirected drive
        push di
        xor  ax, ax
        mov  cx, CDS_ENTRY_SIZE / 2
        cld
        rep  stosw
        pop  di

        mov  al, [init_drive]
        add  al, 'A'
        mov  [es:di+0x00], al
        mov  byte [es:di+0x01], ':'
        mov  byte [es:di+0x02], '\'
        mov  byte [es:di+0x03], 0
        mov  word [es:di+0x43], CDS_FLAGS_NETVAL
        mov  word [es:di+0x49], 0xFFFF
        mov  word [es:di+0x4F], 2   ; root backslash offset

        ; 6. Query Swappable Data Area (INT 21h AX=5D06h -> DS:SI)
        push ds
        mov  ax, 0x5D06
        int  0x21
        mov  ax, ds
        pop  ds
        mov  [init_sda_seg], ax
        mov  [init_sda_off], si

        ; 7. Register pointers & drive with SIMH HostFS
        mov  ax, cs
        mov  [init_scr_seg], ax
        mov  word [init_scr_off], lfn_scratch

        mov  dx, HOSTFS_PORT_SEG
        mov  ax, cs
        out  dx, ax
        mov  dx, HOSTFS_PORT_OFF
        mov  ax, init_blk
        out  dx, ax
        mov  dx, HOSTFS_PORT_CMD
        mov  al, HOSTFS_CMD_INIT
        out  dx, al
        in   al, dx
        cmp  al, 1
        je   .init_ok
        mov  dx, msg_init_err
        jmp  .fail

.init_ok:
        ; 8. Hook INT 2Fh and INT 21h
        mov  ax, 0x352F
        int  0x21
        mov  [old_int2f], bx
        mov  [old_int2f+2], es

        mov  ax, 0x3521
        int  0x21
        mov  [old_int21], bx
        mov  [old_int21+2], es

        mov  ax, 0x252F
        mov  dx, int2f_handler
        int  0x21

        mov  ax, 0x2521
        mov  dx, int21_handler
        int  0x21

        ; 9. Print confirmation banner
        mov  al, [init_drive]
        add  al, 'A'
        mov  [msg_ok_drv], al
        mov  ah, 0x09
        mov  dx, msg_ok
        int  0x21

        ; 10. Free environment segment and stay resident
        mov  ax, [0x2C]
        test ax, ax
        jz   .tsr
        mov  es, ax
        mov  ah, 0x49
        int  0x21
.tsr:
        mov  dx, resident_end
        add  dx, 15
        shr  dx, 4
        mov  ax, 0x3100
        int  0x21

.fail:
        mov  ah, 0x09
        int  0x21
        mov  ax, 0x4C01
        int  0x21

; Input: AL = drive index (0..25); Output: ES:DI = CDS entry pointer (preserves AX)
get_cds_ptr:
        push ax
        xor  ah, ah
        mov  bl, CDS_ENTRY_SIZE
        mul  bl                     ; AX = drive_idx * 88
        add  ax, [cds_base_off]
        mov  di, ax
        mov  es, [cds_base_seg]
        pop  ax
        ret

; Installer working storage
req_explicit:   db 0
req_drive:      db 25
lastdrive:      db 0
cds_base_off:   dw 0
cds_base_seg:   dw 0

init_blk:
init_sda_seg:   dw 0
init_sda_off:   dw 0
init_cds_seg:   dw 0
init_cds_off:   dw 0
init_scr_seg:   dw 0
init_scr_off:   dw 0
init_drive:     db 0
init_dos_maj:   db 0
init_dos_min:   db 0
                db 0

msg_ok:         db 'SIMH HostFS mounted on '
msg_ok_drv:     db 'Z:\ (INT 2Fh + LFN)', 13, 10, '$'
msg_no_dev:     db 'HOSTFS: Device not attached (use ATTACH HOSTFS <dir>).', 13, 10, '$'
msg_old_dos:    db 'HOSTFS: Requires MS-DOS 4.0 or later.', 13, 10, '$'
msg_lastdrv:    db 'HOSTFS: Drive exceeds LASTDRIVE (set LASTDRIVE=Z in CONFIG.SYS).', 13, 10, '$'
msg_no_slot:    db 'HOSTFS: No free drive letter available.', 13, 10, '$'
msg_in_use:     db 'HOSTFS: Requested drive letter is already in use.', 13, 10, '$'
msg_init_err:   db 'HOSTFS: Host initialization failed.', 13, 10, '$'
