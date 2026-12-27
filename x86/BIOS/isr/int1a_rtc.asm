; Modified for simh-ng (Copyright (c) 2026 Richard Fogle); upstream b-dmitry1/BIOS (MIT).
	; RTC (IBM PC/AT INT 1Ah: 00h/01h BDA ticks, 02h-05h MC146818 CMOS RTC)
int1a:
	cmp ah, 0x00
	je int1a_get_ticks
	cmp ah, 0x01
	je int1a_set_ticks
	cmp ah, 0x02
	je int1a_get_rtc_time
	cmp ah, 0x03
	je int1a_set_rtc_time
	cmp ah, 0x04
	je int1a_get_rtc_date
	cmp ah, 0x05
	je int1a_set_rtc_date

	mov ah, 0x86
	jmp iret_carry_on

int1a_get_ticks:
	push ds
	mov cx, 0x40
	mov ds, cx
	mov cx, [ticks_high]
	mov dx, [ticks_low]
	mov al, [new_day]
	xor [new_day], al
	pop ds
	iret

int1a_set_ticks:
	push ds
	push cx
	mov cx, 0x40
	mov ds, cx
	pop cx
	mov [ticks_high], cx
	mov [ticks_low], dx
	mov byte [new_day], 0
	pop ds
	iret

; Helper: read CMOS register AL -> AL
int1a_cmos_rd:
	out 0x70, al
	in al, 0x71
	ret

; Helper: write AH to CMOS register AL
int1a_cmos_wr:
	out 0x70, al
	mov al, ah
	out 0x71, al
	ret

; AH=02h: Read Real-Time Clock Time -> CH=hours, CL=mins, DH=secs (BCD), DL=DST, CF=0
int1a_get_rtc_time:
	mov al, 0x04
	call int1a_cmos_rd
	mov ch, al
	mov al, 0x02
	call int1a_cmos_rd
	mov cl, al
	mov al, 0x00
	call int1a_cmos_rd
	mov dh, al
	xor dl, dl
	xor ah, ah
	clc
	jmp iret_carry

; AH=03h: Set Real-Time Clock Time (CH=hours, CL=mins, DH=secs in BCD)
int1a_set_rtc_time:
	mov al, 0x04
	mov ah, ch
	call int1a_cmos_wr
	mov al, 0x02
	mov ah, cl
	call int1a_cmos_wr
	mov al, 0x00
	mov ah, dh
	call int1a_cmos_wr
	xor ah, ah
	clc
	jmp iret_carry

; AH=04h: Read Real-Time Clock Date -> CH=century, CL=year, DH=month, DL=day (BCD), CF=0
int1a_get_rtc_date:
	mov al, 0x32
	call int1a_cmos_rd
	mov ch, al
	mov al, 0x09
	call int1a_cmos_rd
	mov cl, al
	mov al, 0x08
	call int1a_cmos_rd
	mov dh, al
	mov al, 0x07
	call int1a_cmos_rd
	mov dl, al
	xor ah, ah
	clc
	jmp iret_carry

; AH=05h: Set Real-Time Clock Date (CH=century, CL=year, DH=month, DL=day in BCD)
int1a_set_rtc_date:
	mov al, 0x32
	mov ah, ch
	call int1a_cmos_wr
	mov al, 0x09
	mov ah, cl
	call int1a_cmos_wr
	mov al, 0x08
	mov ah, dh
	call int1a_cmos_wr
	mov al, 0x07
	mov ah, dl
	call int1a_cmos_wr
	xor ah, ah
	clc
	jmp iret_carry
