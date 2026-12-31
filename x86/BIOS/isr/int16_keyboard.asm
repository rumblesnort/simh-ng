; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
	; Keyboard

int16:
	push di
	push ds
	mov di, 0x40
	mov ds, di

	; Wait for interrupt controller to process keyboard interrupt
	sti
	push cx
	mov cx, 5
	loop $
	pop cx
	cli

	cmp ah, 0
	je keyb_get
	cmp ah, 1
	je keyb_peek
	cmp ah, 2
	je keyb_shift

	cmp ah, 0x10
	je keyb_get
	cmp ah, 0x11
	je keyb_peek
	cmp ah, 0x12
	je keyb_shift

	mov ah, 0x86
	xor al, al
	jmp keyb_done

keyb_get:
	mov ax, [keybuf_tail]
	cmp ax, [keybuf_head]
	jne .have_key
	sti
	hlt				; Park vCPU until keyboard/timer IRQ wakes it
	cli
	jmp keyb_get
.have_key:
	mov di, [keybuf_head]
	cmp di, 0x1E
	jb .rst_h
	cmp di, 0x3E
	jb .h_ok
.rst_h:
	mov di, 0x1E
.h_ok:
	mov ax, [di]
	add di, 2
	cmp di, 0x3E
	jb .no_wrap
	mov di, 0x1E
.no_wrap:
	mov [keybuf_head], di

	xor di, di
	add di, 1
	jmp keyb_done

keyb_peek:
	mov ax, [keybuf_tail]
	cmp ax, [keybuf_head]
	je keyb_done

	mov di, [keybuf_head]
	cmp di, 0x1E
	jb .rst_p
	cmp di, 0x3E
	jb .p_ok
.rst_p:
	mov di, 0x1E
.p_ok:
	mov ax, [di]

	xor di, di
	add di, 1
	jmp keyb_done

keyb_shift:
	mov ax, [keyboard_flags]
	jmp keyb_done

keyb_done:
	pop ds
	pop di
	jmp iret_zero
