; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).

%include "data/video_init.asm"

; TODO: Add Bochs's specific values to replace their own VGA BIOS

; write_regs
; Writes default values to a graphic registers
; In:
;   DX = index register port
;   CS:SI = table address
;   CX = number of bytes
;   AL = start reg
write_regs:
	mov ah, [cs:si]
	out dx, ax
	inc al
	add si, VIDEO_TABLE_COLS
	loop write_regs
	ret

; calc_video_table_column
; Calculates the column number of init tables
; In:
;   AL = video mode
; Out:
;   BX = table column
calc_video_table_column:
	xor bh, bh
	mov bl, al
	cmp al, 6
	jle calc_video_table_column_done
	mov bl, 7
	cmp al, 0x0D
	je calc_video_table_column_done
	inc bl
	cmp al, 0x0E
	je calc_video_table_column_done
	inc bl
	cmp al, 0x10
	je calc_video_table_column_done
	inc bl
	cmp al, 0x12
	je calc_video_table_column_done
	inc bl	

calc_video_table_column_done:
	ret

%if (NO_CGA_GLYPHS != 1)
load_font:
	mov dx, 0x3c4
	mov ax, 0x0100 ; SQ00: reset
	out dx, ax
	mov ax, 0x0402 ; SQ02: plane 2
	out dx, ax
	mov ax, 0x0704 ; SQ04: disable chain-4
	out dx, ax
	mov ax, 0x0300 ; SQ00: end reset
	out dx, ax

	mov dx, 0x3ce
	mov ax, 0x0204 ; GC04: plane 2
	out dx, ax
	mov ax, 0x0005 ; GC05: disable odd/even
	out dx, ax
	mov ax, 0x0006 ; GC06: 0xA0000
	out dx, ax

	push es
	push ds
	mov ax, 0xA000
	mov es, ax
	xor di, di
	mov ax, cs
	mov ds, ax
	mov si, cga_font
	mov cx, 128
load_font_loop:
	push cx
	mov cx, 8
load_font_loop1:
	lodsb
	stosb
	stosb	   ; Convert 8x8 to 8x16
	loop load_font_loop1
	mov cx, 16
	xor al, al
	rep stosb  ; Zero next 16 bytes
	pop cx
	loop load_font_loop
	pop ds
	pop es

	mov dx, 0x3c4
	mov ax, 0x0100 ; SQ00: reset
	out dx, ax
	mov ax, 0x0302 ; SQ02: planes 0 and 1
	out dx, ax
	mov ax, 0x0304 ; SQ04: restore odd/even
	out dx, ax
	mov ax, 0x0300 ; SQ00: end reset
	out dx, ax

	mov dx, 0x3ce
	mov ax, 0x0004 ; GC04: plane 0
	out dx, ax
	mov ax, 0x1005 ; GC05: restore odd/even
	out dx, ax
	mov ax, 0x0E06 ; GC06: 0xB8000
	out dx, ax

	ret
%endif

; write_regs
; Writes default values from mode tables
; In:
;   BX = init table column
init_vga_regs:
	; Misc output
	mov dx, 0x3c2
	mov al, 0x63
	out dx, al

	; Sequence controller
	mov si, bx
	add si, seq_table
	mov dx, 0x3c4
	mov cx, 5
	xor al, al
	call write_regs

	; CRT registers
	mov dx, 0x3d4
	mov al, 0x11
	out dx, al
	inc dx
	xor al, al
	out dx, al	; Remove write protection
	dec dx
	mov si, bx
	add si, crt_table
	mov cx, 25
	xor al, al
	call write_regs
	
	; Graphic controller
	mov si, bx
	add si, gc_table
	mov dx, 0x3ce
	mov cx, 9
	xor al, al
	call write_regs

	; Attribute controller	
	; Switch port 0x3C0 to address mode
	mov dx, 0x3DA
	in al, dx

	mov si, bx
	add si, ac_table
	mov cx, 21
	mov dx, 0x3c0
	xor al, al
init_vga_regs_ac:
	; Index
	out dx, al
	mov ah, [cs:si]
	add si, VIDEO_TABLE_COLS
	xchg al, ah
	; Value
	out dx, al
	xchg al, ah
	inc al
	loop init_vga_regs_ac

%if (NO_CGA_GLYPHS != 1)
	cmp byte [video_mode], 3
	jg done_load_font
	call load_font
done_load_font:
%endif

	; Enable video, 80x25
	mov dx, 0x3d8
	mov al, 9
	out dx, al
	
	; CGA palette
	mov dx, 0x3d9
	mov al, 7
	out dx, al

	; Switch port 0x3C0 to address mode
	mov dx, 0x3DA
	in al, dx

	; Lock 16-color palette
	mov dx, 0x3c0
	mov al, 0x20
	out dx, al

	; Enable blink, video, hi-res
	mov dx, 0x3b8
	mov al, 0x29
	out dx, al

	ret

clear_framebuffer:
	mov al, [video_mode]
	test al, 0x80
	jnz clear_framebuffer_done
	mov ax, 0xA000
	mov es, ax
	xor di, di
	mov cx, 32768
	xor ax, ax
	rep stosw
	mov ax, 0xB000
	mov es, ax
	xor di, di
	mov cx, 32768
	mov ax, 0x720
	cmp byte [video_mode], 3
	jle fill_7
	xor ax, ax
fill_7:
	rep stosw
clear_framebuffer_done:
	ret

colors:
	db 0, 0, 0
	db 0, 0, 42
	db 0, 42, 0
	db 0, 42, 42
	db 42, 0, 0
	db 42, 0, 42
	db 42, 21, 0
	db 42, 42, 42
	db 21, 21, 21
	db 21, 21, 63
	db 21, 63, 21
	db 21, 63, 63
	db 63, 21, 21
	db 63, 21, 63
	db 63, 63, 21
	db 63, 63, 63

set_video_mode:
	push ax
	push bx
	push cx
	push dx

	mov [video_mode], al
	and al, 0x7F

	; Disable VBE SVGA Dispi when switching to a standard VGA mode
	mov dx, 0x01CE
	mov ax, 4
	out dx, ax
	inc dx
	xor ax, ax
	out dx, ax

	; FPGA or emulator video mode register
	mov al, [video_mode]
	and al, 0x7F
	out PORT_VMODE, al

	; Mode 0x6A = VESA 800x600x16 planar (use Mode 12h base + 800x600 CRTC)
	cmp al, 0x6A
	jne .std_mode
	mov al, 0x12
.std_mode:
	call calc_video_table_column

	; Configure graphics controller
	call init_vga_regs

	; If Mode 0x6A (800x600x16 planar), patch CRTC to 800x600
	mov al, [video_mode]
	and al, 0x7F
	cmp al, 0x6A
	jne .not_6a
	mov dx, 0x03D4
	mov ax, 0x6301		; HDEND = 99 -> 800 px
	out dx, ax
	mov ax, 0xF007		; OVERFLOW: VDE bit 8=0, bit 9=1 (512)
	out dx, ax
	mov ax, 0x5712		; VDEND = 0x57 -> 512 + 87 + 1 = 600 px
	out dx, ax
	mov ax, 0x3213		; OFFSET = 50 -> 100 bytes/line
	out dx, ax
.not_6a:

	; Write default BIOS values
	mov byte [video_attr], 7
	mov byte [video_page], 0
	mov word [cursor_pos], 0
	mov word [cursor_pos + 2], 0
	mov word [cursor_pos + 4], 0
	mov word [cursor_pos + 6], 0
	mov word [cursor_pos + 8], 0
	mov word [cursor_pos + 10], 0
	mov word [cursor_pos + 12], 0
	mov word [cursor_pos + 14], 0
	mov byte [cursor_lines], 6
	mov byte [cursor_lines + 1], 7
	mov byte [video_rows], 24
	mov word [video_regen_size], 0x4000

	; Get Chars per line
	mov si, bx
	add si, video_cols
	mov al, [cs:si]
	xor ah, ah
	mov [chars_per_line], ax

	; Set default 64-entry EGA-compatible 6-bit DAC palette (0x00..0x3F)
	; Covers standard 0..7, brown 0x14, and bright 0x38..0x3F used by Mode 12h/6Ah
	mov dx, 0x3c6
	mov al, 0xFF
	out dx, al
	mov dx, 0x3c8
	xor al, al
	out dx, al
	inc dx
	xor bl, bl
defaultpalette:
	; R = ((bl & 4) ? 42 : 0) + ((bl & 0x20) ? 21 : 0)
	xor al, al
	test bl, 0x04
	jz .r1
	add al, 42
.r1:
	test bl, 0x20
	jz .r2
	add al, 21
.r2:
	out dx, al
	; G = ((bl & 2) ? 42 : 0) + ((bl & 0x10) ? 21 : 0)
	xor al, al
	test bl, 0x02
	jz .g1
	add al, 42
.g1:
	test bl, 0x10
	jz .g2
	add al, 21
.g2:
	out dx, al
	; B = ((bl & 1) ? 42 : 0) + ((bl & 0x08) ? 21 : 0)
	xor al, al
	test bl, 0x01
	jz .b1
	add al, 42
.b1:
	test bl, 0x08
	jz .b2
	add al, 21
.b2:
	out dx, al
	inc bl
	cmp bl, 64
	jb defaultpalette

	call clear_framebuffer

	mov al, [video_mode]
	and al, 0x7F
	mov [video_mode], al

	pop dx
	pop cx
	pop bx
	pop ax	

	jmp int10_done
