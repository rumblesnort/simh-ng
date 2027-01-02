; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; drivers/optrom.asm: PCI/ISA Option ROM Scanner [PCI-FW21] §6.2
; Scans 2 KB-aligned segments from BOARD_OPTROM_START_SEG (0xC000) to
; BOARD_OPTROM_END_SEG (0xF000):
;   - Verifies 0x55 0xAA signature at offset +0
;   - Validates non-zero 512-byte block count at offset +2 within ceiling
;   - Verifies 8-bit modular byte checksum == 0 across full ROM length
;   - Rejects corrupt-checksum ROMs cleanly without executing them
;   - Matches optional PCIR Vendor/Device ID against PCI bus 0 to pass BDF in AX
;   - CALL FAR offset +3 (DS=0x0040, ES=rom_seg, AX=bdf)
;   - Advances past the ROM's rounded-up 2 KB boundary

cpu 386

optrom_scan:
	push ax
	push bx
	push cx
	push dx
	push si
	push di
	push bp
	push ds
	push es

	mov ax, 0x0040
	mov ds, ax
	mov word [bios_temp + 2], BOARD_OPTROM_START_SEG
	mov word [bios_temp], 0x0003

.scan_loop:
	mov ax, [bios_temp + 2]
	cmp ax, BOARD_OPTROM_END_SEG
	jae .scan_done
	mov es, ax

	; Check 0x55 0xAA Option ROM signature
	cmp word [es:0x0000], 0xAA55
	jne .advance_2k

	; Read length in 512-byte blocks; reject zero-length ROMs
	xor ax, ax
	mov al, [es:0x0002]
	test ax, ax
	jz .advance_2k
	mov bp, ax			; BP = 512-byte block count

	; Ensure (seg + blocks * 0x20) <= BOARD_OPTROM_END_SEG (no wrap)
	mov cx, bp
	shl cx, 5			; blocks * 512 / 16 = paragraphs
	mov bx, [bios_temp + 2]
	add bx, cx
	jc .advance_2k
	cmp bx, BOARD_OPTROM_END_SEG
	ja .advance_2k

	; Verify 8-bit modular checksum across all BP * 512 bytes
	xor dl, dl			; DL = running checksum
	mov bx, [bios_temp + 2]		; current 512-byte sub-segment
	mov di, bp			; remaining blocks
.ck_block:
	mov es, bx
	xor si, si
	mov cx, 512
.ck_byte:
	add dl, [es:si]
	inc si
	loop .ck_byte
	add bx, 0x0020			; +512 bytes
	dec di
	jnz .ck_block

	; Restore ES = ROM base segment
	mov es, [bios_temp + 2]

	test dl, dl
	jz .ck_ok

	; Corrupt checksum: log to debug UART and reject cleanly
	mov si, msg_optrom_bad
	call optrom_dbg_str
	mov ax, [bios_temp + 2]
	mov al, ah
	call print_h8
	mov ax, [bios_temp + 2]
	call print_h8
	mov al, 13
	out DEBUG_UART, al
	mov al, 10
	out DEBUG_UART, al
	jmp .advance_2k

.ck_ok:
	; Determine PCI BDF (bus 0, devfn) if a valid PCIR structure is present
	xor ax, ax			; Default AX = 0x0000 (ISA / built-in)
	mov di, [es:0x0018]
	cmp di, 0x0020
	jb .call_rom
	cmp di, 0x01C0
	ja .call_rom
	cmp word [es:di], 'PC'
	jne .call_rom
	cmp word [es:di + 2], 'IR'
	jne .call_rom
	mov bx, [es:di + 4]		; BX = Vendor ID
	mov cx, [es:di + 6]		; CX = Device ID
	call optrom_find_pci_bdf	; Returns AX = BDF or 0x0000

.call_rom:
	; Log valid Option ROM discovery (skip noisy VGA if not needed, or log all)
	push ax
	mov si, msg_optrom_ok
	call optrom_dbg_str
	mov ax, [bios_temp + 2]
	mov al, ah
	call print_h8
	mov ax, [bios_temp + 2]
	call print_h8
	mov al, 13
	out DEBUG_UART, al
	mov al, 10
	out DEBUG_UART, al
	pop ax

	push bp
	push word [bios_temp + 2]
	mov word [bios_temp], 0x0003
	call far [bios_temp]
	pop bx
	pop bp

	; Restore DS = 0x0040 and scan cursor from stack (P1-36)
	mov ax, 0x0040
	mov ds, ax
	mov [bios_temp + 2], bx

	; Advance past rounded-up 2 KB boundary: ((bp + 3) & ~3) << 5 paragraphs
	add bp, 3
	and bp, 0xFFFC
	shl bp, 5
	add [bios_temp + 2], bp
	jmp .scan_loop

.advance_2k:
	add word [bios_temp + 2], 0x0080
	jmp .scan_loop

.scan_done:
	pop es
	pop ds
	pop bp
	pop di
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	ret

; Helper: find PCI bus 0 devfn matching BX=VID, CX=DID -> AX=BDF (0 if none)
optrom_find_pci_bdf:
	push bx
	push cx
	push dx
	push esi
	push di
	xor eax, eax
	mov ax, cx
	shl eax, 16
	mov ax, bx
	mov esi, eax			; ESI = (DID << 16) | VID
	xor di, di			; devfn 0..255
.fp_loop:
	cmp di, 256
	jae .fp_none
	xor eax, eax
	mov ax, di
	shl eax, 8
	or eax, 0x80000000
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	cmp eax, esi
	je .fp_found
	inc di
	jmp .fp_loop
.fp_found:
	mov ax, di
	jmp .fp_ret
.fp_none:
	xor ax, ax
.fp_ret:
	pop di
	pop esi
	pop dx
	pop cx
	pop bx
	ret

; Helper: write null-terminated CS:SI string to DEBUG_UART (0xBC)
optrom_dbg_str:
	push ax
.ods_loop:
	mov al, [cs:si]
	inc si
	test al, al
	jz .ods_done
	out DEBUG_UART, al
	jmp .ods_loop
.ods_done:
	pop ax
	ret

msg_optrom_ok:
	db "OPTROM OK @", 0
msg_optrom_bad:
	db "OPTROM BAD CKSUM @", 0

cpu 8086
