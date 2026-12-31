; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
	; Set interrupt controller (PICs 8259) registers
	mov al, 0x11	; ICW1: Edge triggered mode, cascade, ICW4 needed
	out 0x20, al
	mov al, 0x08	; ICW2: Table start at 8
	out 0x21, al
	mov al, 0x04	; ICW3: Slave connected to IR2
	out 0x21, al
	mov al, 0x01	; ICW4: 8086 mode, normal EOI
	out 0x21, al
	mov al, 0x00	; OCW1: enable IRQs 0-7
	out 0x21, al
	mov al, 0x20	; OCW2: end of interrupt just in case
	out 0x20, al
	mov al, 0x08	; OCW3: reset OCW3
	out 0x20, al

	mov al, 0x11	; ICW1: Edge triggered mode, cascade, ICW4 needed
	out 0xA0, al
	mov al, 0x70	; ICW2: Table start at 0x70 (PC/AT slave IRQs 8-15 -> INT 70h-77h)
	out 0xA1, al
	mov al, 0x02	; ICW3: Slave
	out 0xA1, al
	mov al, 0x01	; ICW4: 8086 mode, normal EOI
	out 0xA1, al
	; OCW1: mask IRQs 8-15 except IRQ 14 (primary IDE).  [IBM-PCAT] INT 13h
	; waits for the IRQ 14 completion interrupt (INT 76h sets 0040:008Eh).
	mov al, 0xBF
	out 0xA1, al
	mov al, 0x20	; OCW2: end of interrupt just in case
	out 0xA0, al
	mov al, 0x08	; OCW3: reset OCW3
	out 0xA0, al

; No return from here (inline code!)
