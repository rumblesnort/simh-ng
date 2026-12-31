; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
	; Traps / faults
	; If your system working properly this will never be executed
	; Otherwise you will see red error code in the top left corner of the screen
	; and in the debug console. This may indicate RAM controller or CPU error

trap:
	mov dx, 0xB800
	mov ds, dx

	mov ah, 12
	mov di, 150
	cld
	
	mov al, 'T'
	out DEBUG_UART, al
	stosw
	mov al, 'r'
	out DEBUG_UART, al
	stosw
	mov al, 'a'
	out DEBUG_UART, al
	stosw
	mov al, 'p'
	out DEBUG_UART, al
	stosw
	mov al, bl
	out DEBUG_UART, al
	stosw

	mov al, 3
	out PORT_VMODE, al

	jmp $

int00:
	mov bl, 'Z'
	jmp trap

int01:
	iret
	mov bl, 'D'
	jmp trap

int02:
	mov bl, 'N'
	jmp trap

int03:
	; Standard PC/AT BIOS INT 03h returns cleanly via IRET (IBM PC DOS 2000
	; FDISK writes 0xCC at MBR offset 0x7C00 expecting a no-op BIOS INT 3).
	iret

int04:
	; [IBM-PCAT] Default BIOS INT 04h (INTO overflow) returns cleanly via IRET.
	iret

int05:
	; [IBM-PCAT] Default BIOS INT 05h (Print Screen / BOUND) returns cleanly via IRET.
	iret

int06:
	mov bl, 'I'
	jmp trap

int07:
	push bp
	mov bp, sp
	add word [bp + 2], 2
	pop bp
	iret
	mov bl, 'E'
	jmp trap
