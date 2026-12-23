	; Partial implementation of PC/AT int 15h
	; Designed for use with FPGA / emulator and
	; Intel 386EX / Texas Instruments 486 / Cyrix 486 CPUs

%include "drivers/a20.asm"

int15:
	cmp ah, 0x24
	je int15_a20
	cmp ax, 0x5305
	je int15_apm_idle
	cmp ah, 0x88
	je int15_memsize
	cmp ah, 0xC0
	je int15_getconfig
	cmp ah, 0xC2
	je int15_ps2_mouse
	cmp ax, 0xE801
	je int15_memsize2
	cmp ah, 0x8A
	je int15_memsize3

	mov ah, 0x86
	jmp iret_carry_on

; IBM PS/2 Pointing Device BIOS Interface (INT 15h AH=C2h)
; Required by Windows 95 VMOUSE.VXD to detect and initialize the PS/2 AUX mouse.
int15_ps2_mouse:
	cmp al, 0x00			; Enable / disable pointing device
	je .c2_enable
	cmp al, 0x01			; Reset pointing device
	je .c2_reset
	cmp al, 0x02			; Set sample rate
	je .c2_ok
	cmp al, 0x03			; Set resolution
	je .c2_ok
	cmp al, 0x04			; Read device type (ID = 0x00 standard PS/2)
	je .c2_id
	cmp al, 0x05			; Initialize pointing device interface
	je .c2_ok
	cmp al, 0x06			; Extended commands (BH=0 status, BH=1/2 scaling)
	je .c2_ext
	cmp al, 0x07			; Set pointing device handler address (ES:BX)
	je .c2_ok
	mov ah, 0x01			; Invalid function
	jmp iret_carry_on

.c2_enable:
	push ax
	mov al, 0xA8			; i8042: enable AUX interface
	out 0x64, al
	mov al, 0xD4			; i8042: write next byte to AUX
	out 0x64, al
	mov al, 0xF5			; Disable data reporting (BH=0)
	or bh, bh
	jz .c2_send_en
	mov al, 0xF4			; Enable data reporting (BH=1)
.c2_send_en:
	out 0x60, al
	in al, 0x60			; Drain ACK
	pop ax
	jmp .c2_ok

.c2_reset:
	push ax
	mov al, 0xA8			; i8042: enable AUX interface
	out 0x64, al
	mov al, 0xD4
	out 0x64, al
	mov al, 0xFF			; PS/2 mouse reset
	out 0x60, al
	in al, 0x60			; Drain ACK (0xFA)
	in al, 0x60			; BAT result (0xAA)
	in al, 0x60			; Device ID (0x00)
	pop ax
	mov bx, 0xAA00			; BH=0xAA (BAT OK), BL=0x00 (mouse ID)
	jmp .c2_ok

.c2_id:
	xor bh, bh			; BH=0x00 (standard PS/2 mouse)
	jmp .c2_ok

.c2_ext:
	or bh, bh
	jnz .c2_ok			; BH=1/2 set scaling -> OK
	xor bl, bl			; Status byte (stream mode)
	mov cl, 0x02			; Resolution = 4 counts/mm
	mov dl, 100			; Sample rate = 100 reports/sec
	jmp .c2_ok

.c2_ok:
	xor ah, ah
	clc
	jmp iret_carry

int15_a20:
	cmp al, 0
	je int15_a20_disable
	cmp al, 1
	je int15_a20_enable
	cmp al, 2
	je int15_a20_get
	cmp al, 3
	je int15_a20_get_support
	mov ah, 0x86
	stc
	jmp iret_carry

int15_a20_disable:
	push ax
	call a20_disable
	pop ax

	xor ah, ah
	clc
	jmp iret_carry

int15_a20_enable:
	push ax
	call a20_enable
	pop ax

	xor ah, ah
	clc
	jmp iret_carry

int15_a20_get:
	call a20_get

	xor ah, ah
	clc
	jmp iret_carry

int15_a20_get_support:
	xor ah, ah
%if ((CPU == CPU_CX486) || (CPU == CPU_TI486))
	; No switch via port 0x92 support
	mov bx, 0
%else
	; Can use port 0x92
	mov bx, 0x02
%endif
	clc
	jmp iret_carry

int15_memsize:
	mov ax, EXT_RAM_SIZE
	clc
	jmp iret_carry

int15_memsize2:
	mov ax, EXT_RAM_SIZE
	mov cx, ax
	xor bx, bx
	mov dx, bx
	clc
	jmp iret_carry

int15_memsize3:
	mov ax, EXT_RAM_SIZE
	xor dx, dx
	clc
	jmp iret_carry

int15_getconfig:
	mov bx, 0xF000
	mov es, bx
	mov bx, int15_system_config
	mov ah, 0
	clc
	jmp iret_carry
	

int15_system_config:
	dw 8		; Size
	db 0xFC		; Computer type (PC)
	db 0x00		; Model
	db 0x01		; BIOS revision
	db 0xE4		; Feature information (bit 2 = PS/2 pointing device installed)
	db 0x02		; Feature 2, we could use Micro Channel Implemented bit
			; to make himem.sys think we are PS/2
	db 0
	db 0
	db 0

; APM 1.1 CPU Idle (INT 15h AX=5305h): park vCPU until next IRQ
int15_apm_idle:
	sti
	hlt
	clc
	jmp iret_carry

