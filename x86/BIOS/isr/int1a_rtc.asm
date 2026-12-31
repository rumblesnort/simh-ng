; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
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
	cmp ah, 0xB1
	je int1a_pci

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

; =========================================================================
; Clean-room PCI BIOS 2.1 [PCI-BIOS21] Mechanism #1 (INT 1Ah AH=B1h)
;   AL=01h: Installation Check (EDX='PCI ', AL=01h, BX=0210h, CL=00h)
;   AL=02h: Find PCI Device (CX=dev, DX=ven, SI=index -> BH=bus, BL=devfn)
;   AL=03h: Find PCI Class Code (ECX[23:0]=class, SI=index -> BH=bus, BL=devfn)
;   AL=08h..0Ah: Read Config Byte/Word/Dword via 0xCF8/0xCFC
;   AL=0Bh..0Dh: Write Config Byte/Word/Dword via 0xCF8/0xCFC
;   Unsupported subfunctions: AH=81h, CF=1
; =========================================================================
cpu 386

int1a_pci:
	cmp al, 0x01
	je int1a_pci_present
	cmp al, 0x02
	je int1a_pci_find_dev
	cmp al, 0x03
	je int1a_pci_find_class
	cmp al, 0x08
	je int1a_pci_rd8
	cmp al, 0x09
	je int1a_pci_rd16
	cmp al, 0x0A
	je int1a_pci_rd32
	cmp al, 0x0B
	je int1a_pci_wr8
	cmp al, 0x0C
	je int1a_pci_wr16
	cmp al, 0x0D
	je int1a_pci_wr32
	mov ah, 0x81			; FUNC_NOT_SUPPORTED
	jmp iret_carry_on

; AL=01h: PCI BIOS Present [PCI-BIOS21] §3.2.1
int1a_pci_present:
	mov ah, 0x00
	mov al, 0x01			; Mechanism #1 supported
	mov bx, 0x0210			; Interface Level 2.1 (BCD)
	mov cl, 0x00			; Last PCI bus = 0
	mov edx, 0x20494350		; 'PCI ' signature
	jmp iret_carry_off

; Internal helper: write Mechanism #1 0xCF8 address for BH=bus, BL=devfn, DI=reg
; Returns DX = 0xCFC + (DI & 3). Clobbers EAX, DX.
int1a_pci_set_addr:
	xor eax, eax
	mov ax, bx			; AX = (bus << 8) | devfn
	shl eax, 8			; EAX = (bus << 16) | (devfn << 8)
	mov dx, di
	and dx, 0x00FC
	or ax, dx
	or eax, 0x80000000		; Config enable bit
	mov dx, 0x0CF8
	out dx, eax
	mov dx, di
	and dx, 0x0003
	add dx, 0x0CFC
	ret

; AL=02h: Find PCI Device [PCI-BIOS21] §3.2.2
int1a_pci_find_dev:
	cmp dx, 0xFFFF
	jne .fd_ok
	mov ah, 0x83			; BAD_VENDOR_ID
	jmp iret_carry_on
.fd_ok:
	push eax
	push ecx
	push edx
	push esi
	push bp
	shl ecx, 16
	mov cx, dx			; ECX = (DeviceID << 16) | VendorID
	xor bp, bp			; devfn 0..255 on bus 0
.fd_loop:
	cmp bp, 256
	jae .fd_not_found
	xor eax, eax
	mov ax, bp
	shl eax, 8
	or eax, 0x80000000
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	cmp eax, 0xFFFFFFFF
	je .fd_empty
	cmp eax, ecx
	jne .fd_chk_mf
	test si, si
	jz .fd_found
	dec si
.fd_chk_mf:
	test bp, 7
	jnz .fd_next1
	xor eax, eax
	mov ax, bp
	shl eax, 8
	or eax, 0x8000000C
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	test eax, 0x00800000		; Header Type bit 7 (multi-function)
	jnz .fd_next1
	add bp, 8
	jmp .fd_loop
.fd_empty:
	test bp, 7
	jnz .fd_next1
	add bp, 8
	jmp .fd_loop
.fd_next1:
	inc bp
	jmp .fd_loop
.fd_found:
	mov bx, bp			; BH=0, BL=devfn
	pop bp
	pop esi
	pop edx
	pop ecx
	pop eax
	xor ah, ah
	jmp iret_carry_off
.fd_not_found:
	pop bp
	pop esi
	pop edx
	pop ecx
	pop eax
	mov ah, 0x86			; DEVICE_NOT_FOUND
	jmp iret_carry_on

; AL=03h: Find PCI Class Code [PCI-BIOS21] §3.2.3
int1a_pci_find_class:
	push eax
	push ecx
	push edx
	push esi
	push bp
	and ecx, 0x00FFFFFF		; 24-bit Class Code
	xor bp, bp
.fc_loop:
	cmp bp, 256
	jae .fc_not_found
	xor eax, eax
	mov ax, bp
	shl eax, 8
	or eax, 0x80000000
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	cmp eax, 0xFFFFFFFF
	je .fc_empty
	xor eax, eax
	mov ax, bp
	shl eax, 8
	or eax, 0x80000008		; Class Code / Revision ID
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	shr eax, 8
	cmp eax, ecx
	jne .fc_chk_mf
	test si, si
	jz .fc_found
	dec si
.fc_chk_mf:
	test bp, 7
	jnz .fc_next1
	xor eax, eax
	mov ax, bp
	shl eax, 8
	or eax, 0x8000000C
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	test eax, 0x00800000
	jnz .fc_next1
	add bp, 8
	jmp .fc_loop
.fc_empty:
	test bp, 7
	jnz .fc_next1
	add bp, 8
	jmp .fc_loop
.fc_next1:
	inc bp
	jmp .fc_loop
.fc_found:
	mov bx, bp			; BH=0, BL=devfn
	pop bp
	pop esi
	pop edx
	pop ecx
	pop eax
	xor ah, ah
	jmp iret_carry_off
.fc_not_found:
	pop bp
	pop esi
	pop edx
	pop ecx
	pop eax
	mov ah, 0x86			; DEVICE_NOT_FOUND
	jmp iret_carry_on

; AL=08h: Read Configuration Byte (BH=bus, BL=devfn, DI=reg -> CL)
int1a_pci_rd8:
	cmp di, 0x0100
	jae int1a_pci_bad_reg
	push eax
	push edx
	call int1a_pci_set_addr
	in al, dx
	mov cl, al
	pop edx
	pop eax
	xor ah, ah
	jmp iret_carry_off

; AL=09h: Read Configuration Word (BH=bus, BL=devfn, DI=reg -> CX)
int1a_pci_rd16:
	cmp di, 0x0100
	jae int1a_pci_bad_reg
	test di, 1
	jnz int1a_pci_bad_reg
	push eax
	push edx
	call int1a_pci_set_addr
	in ax, dx
	mov cx, ax
	pop edx
	pop eax
	xor ah, ah
	jmp iret_carry_off

; AL=0Ah: Read Configuration Dword (BH=bus, BL=devfn, DI=reg -> ECX)
int1a_pci_rd32:
	cmp di, 0x0100
	jae int1a_pci_bad_reg
	test di, 3
	jnz int1a_pci_bad_reg
	push eax
	push edx
	call int1a_pci_set_addr
	in eax, dx
	mov ecx, eax
	pop edx
	pop eax
	xor ah, ah
	jmp iret_carry_off

; AL=0Bh: Write Configuration Byte (BH=bus, BL=devfn, DI=reg, CL=val)
int1a_pci_wr8:
	cmp di, 0x0100
	jae int1a_pci_bad_reg
	push eax
	push edx
	call int1a_pci_set_addr
	mov al, cl
	out dx, al
	pop edx
	pop eax
	xor ah, ah
	jmp iret_carry_off

; AL=0Ch: Write Configuration Word (BH=bus, BL=devfn, DI=reg, CX=val)
int1a_pci_wr16:
	cmp di, 0x0100
	jae int1a_pci_bad_reg
	test di, 1
	jnz int1a_pci_bad_reg
	push eax
	push edx
	call int1a_pci_set_addr
	mov ax, cx
	out dx, ax
	pop edx
	pop eax
	xor ah, ah
	jmp iret_carry_off

; AL=0Dh: Write Configuration Dword (BH=bus, BL=devfn, DI=reg, ECX=val)
int1a_pci_wr32:
	cmp di, 0x0100
	jae int1a_pci_bad_reg
	test di, 3
	jnz int1a_pci_bad_reg
	push eax
	push edx
	call int1a_pci_set_addr
	mov eax, ecx
	out dx, eax
	pop edx
	pop eax
	xor ah, ah
	jmp iret_carry_off

int1a_pci_bad_reg:
	mov ah, 0x87			; BAD_REGISTER_NUMBER
	jmp iret_carry_on

cpu 8086
