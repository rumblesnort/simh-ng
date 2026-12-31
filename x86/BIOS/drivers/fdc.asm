; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Clean-room Intel 82077AA / NEC uPD765 FDC + 8237A DMA2 driver for BIOS INT 13h.
; Uses a 512-byte DMA-safe bounce buffer at 0x9F80:0000 (0x9F800, just below
; the MP table at 0x9FC00) so arbitrary ES:BX buffers never cross a 64 KB ISA
; DMA page boundary.
; Reference: Intel 82077AA Datasheet (290166-007) & IBM PC/AT Technical Reference.

%define FDC_PORT_DOR	0x3F2
%define FDC_PORT_MSR	0x3F4
%define FDC_PORT_FIFO	0x3F5
%define FDC_BOUNCE_SEG	0x9F80

; fdc_out: write AL to FDC data FIFO (0x3F5)
fdc_out:
	push ax
	push dx
	mov ah, al
	mov dx, FDC_PORT_MSR
.wait:
	in al, dx
	and al, 0xC0
	cmp al, 0x80
	jne .wait
	mov al, ah
	mov dx, FDC_PORT_FIFO
	out dx, al
	pop dx
	pop ax
	ret

; fdc_in: read FDC data FIFO (0x3F5) into AL
fdc_in:
	push dx
	mov dx, FDC_PORT_MSR
.wait:
	in al, dx
	and al, 0xC0
	cmp al, 0xC0
	jne .wait
	mov dx, FDC_PORT_FIFO
	in al, dx
	pop dx
	ret

; fdc_setup_dma2: configure 8237A DMA channel 2 for 512 bytes at 0x9F800
; In: AL = DMA mode byte (0x46 = FDC->RAM read, 0x4A = RAM->FDC write)
fdc_setup_dma2:
	push ax
	mov ah, al

	; Mask channel 2
	mov al, 0x06
	out 0x0A, al

	; Clear byte pointer flip-flop
	xor al, al
	out 0x0C, al

	; Set mode
	mov al, ah
	out 0x0B, al

	; Program DMA2 address = 0xF800, page = 0x09 (phys 0x9F800)
	mov al, 0x00
	out 0x04, al
	mov al, 0xF8
	out 0x04, al
	mov al, 0x09
	out 0x81, al

	; Program DMA2 count = 511 (0x01FF = 512 bytes)
	mov al, 0xFF
	out 0x05, al
	mov al, 0x01
	out 0x05, al

	; Unmask channel 2
	mov al, 0x02
	out 0x0A, al

	pop ax
	ret

; fdc_xfer: read or write AL sectors via 82077AA FDC + DMA2
; In:
;   AL = sector count
;   CH = cylinder
;   CL = sector (1..18)
;   DH = head (0..1)
;   ES:BX = caller buffer
;   SI = 0 for read (0xE6 / DMA 0x46), 1 for write (0xC5 / DMA 0x4A)
; Out:
;   CF = 0 on success, CF = 1 on error
fdc_xfer:
	push ax
	push bx
	push cx
	push dx
	push bp
	push di
	push ds
	push es

	; Turn on motor A + enable DMA/IRQ (DOR = 0x1C)
	push ax
	push dx
	mov al, 0x1C
	mov dx, FDC_PORT_DOR
	out dx, al
	pop dx
	pop ax

	mov bp, ax
	and bp, 0x00FF		; BP = remaining sector count
	and cl, 0x3F		; CL = sector number (1..18)

.sec_loop:
	or bp, bp
	jz .ok

	; For write: copy 512 bytes from caller ES:BX -> bounce 0x9F80:0000
	or si, si
	jz .do_dma
	push cx
	push si
	push ds
	push es
	mov ax, es
	mov ds, ax
	mov si, bx
	mov ax, FDC_BOUNCE_SEG
	mov es, ax
	xor di, di
	mov cx, 256
	rep movsw
	pop es
	pop ds
	pop si
	pop cx

.do_dma:
	mov al, 0x46		; FDC -> RAM
	or si, si
	jz .dma_go
	mov al, 0x4A		; RAM -> FDC
.dma_go:
	call fdc_setup_dma2

	; Send 9-byte READ/WRITE DATA command
	mov al, 0xE6		; READ DATA (MT|MFM|SK)
	or si, si
	jz .cmd_go
	mov al, 0xC5		; WRITE DATA (MT|MFM)
.cmd_go:
	call fdc_out
	mov al, dh
	shl al, 1
	shl al, 1		; (head << 2) | drive 0
	call fdc_out
	mov al, ch		; C
	call fdc_out
	mov al, dh		; H
	call fdc_out
	mov al, cl		; R
	call fdc_out
	mov al, 2		; N = 512 bytes/sector
	call fdc_out
	mov al, 18		; EOT = 18
	call fdc_out
	mov al, 0x1B		; GPL
	call fdc_out
	mov al, 0xFF		; DTL
	call fdc_out

	; Read 7 result bytes (ST0, ST1, ST2, C, H, R, N)
	call fdc_in
	mov ah, al		; save ST0 in AH
	call fdc_in		; ST1
	call fdc_in		; ST2
	call fdc_in		; C
	call fdc_in		; H
	call fdc_in		; R
	call fdc_in		; N

	; Check ST0 interrupt code (bits 7..6 must be 00)
	test ah, 0xC0
	jnz .err

	; For read: copy 512 bytes from bounce 0x9F80:0000 -> caller ES:BX
	or si, si
	jnz .advance
	push cx
	push si
	push ds
	mov ax, FDC_BOUNCE_SEG
	mov ds, ax
	xor si, si
	mov di, bx
	mov cx, 256
	rep movsw
	pop ds
	pop si
	pop cx

.advance:
	; Advance ES:BX by 512 bytes (handling 64 KB segment wrap)
	add bx, 512
	jnc .no_wrap
	mov ax, es
	add ax, 0x1000
	mov es, ax
.no_wrap:
	; Advance CHS (18 spt, 2 heads)
	inc cl
	cmp cl, 19
	jb .next_sec
	mov cl, 1
	xor dh, 1
	jnz .next_sec
	inc ch
.next_sec:
	dec bp
	jmp .sec_loop

.ok:
	pop es
	pop ds
	pop di
	pop bp
	pop dx
	pop cx
	pop bx
	pop ax
	clc
	ret

.err:
	pop es
	pop ds
	pop di
	pop bp
	pop dx
	pop cx
	pop bx
	pop ax
	stc
	ret

fdc_read:
	push si
	xor si, si
	call fdc_xfer
	pop si
	ret

fdc_write:
	push si
	mov si, 1
	call fdc_xfer
	pop si
	ret
