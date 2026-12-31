; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
	; Partial implementation of PC/AT int 15h ([IBM-PCAT], [IBM-PS2], [RBIL], [ACPI])
	; Designed for use with FPGA / emulator and
	; Intel 386EX / Texas Instruments 486 / Cyrix 486 CPUs

%include "drivers/a20.asm"

int15:
	cmp ah, 0x24
	je int15_a20
	cmp ax, 0x5305
	je int15_apm_idle
	cmp ah, 0x87
	je int15_block_move
	cmp ah, 0x88
	je int15_memsize
	cmp ah, 0xC0
	je int15_getconfig
	cmp ah, 0xC2
	je int15_ps2_mouse
	cmp ax, 0xE801
	je int15_memsize2
	cmp ax, 0xE820
	je int15_e820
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
	je .c2_init
	cmp al, 0x06			; Extended commands (BH=0 status, BH=1/2 scaling)
	je .c2_ext
	cmp al, 0x07			; Set pointing device handler address (ES:BX)
	je .c2_set_handler
	mov ah, 0x01			; Invalid function
	jmp iret_carry_on

.c2_init:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [ps2_pkt_idx], 0
	pop ds
	pop ax
	jmp .c2_ok

.c2_set_handler:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov word [ps2_cb_off], bx
	mov word [ps2_cb_seg], es
	mov byte [ps2_pkt_idx], 0
	pop ds
	pop ax
	jmp .c2_ok

.c2_enable:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [ps2_pkt_idx], 0
	pop ds
	mov al, 0x20			; i8042: read command byte
	out 0x64, al
	in al, 0x60
	or bh, bh
	jz .c2_cmd_dis
	or al, 0x02			; Enable IRQ12 (PS/2 aux interrupt)
	and al, 0xDF			; Clear AUX clock disable
	jmp .c2_cmd_wr
.c2_cmd_dis:
	and al, 0xFD			; Disable IRQ12
	or al, 0x20			; Set AUX clock disable
.c2_cmd_wr:
	push ax
	mov al, 0x60			; i8042: write command byte
	out 0x64, al
	pop ax
	out 0x60, al
	or bh, bh
	jz .c2_pic_dis
	in al, 0x21			; Unmask master PIC cascade IRQ 2
	and al, 0xFB
	out 0x21, al
	in al, 0xA1			; Unmask slave PIC IRQ 12 (PS/2 mouse)
	and al, 0xEF
	out 0xA1, al
	jmp .c2_pic_done
.c2_pic_dis:
	in al, 0xA1			; Mask slave PIC IRQ 12
	or al, 0x10
	out 0xA1, al
.c2_pic_done:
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
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [ps2_pkt_idx], 0
	pop ds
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

; Hardware IRQ 12 (INT 74h): IBM PS/2 Auxiliary Pointing Device Interrupt
; Reads 1 byte from i8042 port 0x60, accumulates 3-byte packet, and invokes
; the INT 15h AX=C207h far callback (if registered) with (Status, X, Y, 0).
int74_mouse:
	push ax
	push bx
	push cx
	push dx
	push si
	push di
	push bp
	push ds
	push es

	mov ax, 0x40
	mov ds, ax

	in al, 0x64
	and al, 0x21			; OBF (0x01) | AUXB (0x20)
	cmp al, 0x21
	jne .int74_eoi

	in al, 0x60			; Drain AUX byte from i8042
	xor bx, bx
	mov bl, [ps2_pkt_idx]
	cmp bl, 3
	jb .int74_store
	xor bl, bl
.int74_store:
	mov [ps2_pkt + bx], al
	inc bl
	cmp bl, 3
	jb .int74_save_idx
	mov byte [ps2_pkt_idx], 0

	mov ax, [ps2_cb_off]
	or ax, [ps2_cb_seg]
	jz .int74_eoi

	xor ah, ah
	mov al, [ps2_pkt + 0]		; Status byte
	push ax
	mov al, [ps2_pkt + 1]		; X movement
	push ax
	mov al, [ps2_pkt + 2]		; Y movement
	push ax
	xor ax, ax			; Z / reserved (0)
	push ax
	call far [ps2_cb_off]
	add sp, 8
	jmp .int74_eoi

.int74_save_idx:
	mov [ps2_pkt_idx], bl

.int74_eoi:
	mov al, 0x20
	out 0xA0, al
	out 0x20, al

	pop es
	pop ds
	pop bp
	pop di
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	iret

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

; Read MC146818 CMOS register index in AL -> returns byte in AL
int15_cmos_read:
	out 0x70, al
	in al, 0x71
	ret

int15_memsize:
	mov ax, EXT_RAM_SIZE
	clc
	jmp iret_carry

; [RBIL] INT 15h AX=E801h: Get Memory Size for >64M Configurations
; Out: AX = CX = KB between 1 MB and 16 MB (max 0x3C00 = 15,360 KB)
;      BX = DX = 64 KB blocks above 16 MB (from CMOS 0x34/0x35)
int15_memsize2:
	mov al, 0x35
	call int15_cmos_read
	mov bh, al
	mov al, 0x34
	call int15_cmos_read
	mov bl, al
	or bx, bx
	jz .e801_le16m
	mov ax, 0x3C00			; 15,360 KB (1 MB .. 16 MB)
	jmp .e801_done
.e801_le16m:
	mov al, 0x18
	call int15_cmos_read
	mov ah, al
	mov al, 0x17
	call int15_cmos_read
	cmp ax, 0x3C00
	jbe .e801_done
	mov ax, 0x3C00
.e801_done:
	mov cx, ax
	mov dx, bx
	clc
	jmp iret_carry

; [ACPI] / [RBIL] INT 15h AX=E820h: Query System Address Map
; In:  EAX = 0xE820, EBX = continuation (0..4), ECX >= 20, EDX = 'SMAP', ES:DI = buf
; Out: CF = 0, EAX = 'SMAP', ECX = 20, EBX = next index (or 0 on last entry)
cpu 386
int15_e820:
	cmp edx, 0x534D4150		; 'SMAP'
	jne .e820_err
	cmp ecx, 20
	jb .e820_err
	cmp ebx, 5
	jae .e820_err

	push edx

	; Zero 20-byte Address Range Descriptor at ES:DI
	xor eax, eax
	mov dword [es:di + 0], eax
	mov dword [es:di + 4], eax
	mov dword [es:di + 8], eax
	mov dword [es:di + 12], eax
	mov dword [es:di + 16], eax

	cmp bl, 0
	je .e820_low_ram
	cmp bl, 1
	je .e820_ebda
	cmp bl, 2
	je .e820_rom
	cmp bl, 3
	je .e820_ext_ram

	; Entry 4: High APIC (IOAPIC 0xFEC00000 / LAPIC 0xFEE00000) & BIOS ROM alias
	mov dword [es:di + 0], 0xFEC00000
	mov dword [es:di + 8], 0x01400000
	mov dword [es:di + 16], 2	; Type 2 = Reserved
	xor ebx, ebx			; End of map
	jmp .e820_done

.e820_low_ram:
	; Entry 0: Low conventional RAM (matches BDA 0040:0013 / INT 12h)
	push ds
	mov ax, 0x40
	mov ds, ax
	xor eax, eax
	mov ax, [lowram_size]
	pop ds
	shl eax, 10			; KB -> bytes (635 KB = 0x0009EC00)
	mov dword [es:di + 8], eax
	mov dword [es:di + 16], 1	; Type 1 = Usable RAM
	mov ebx, 1
	jmp .e820_done

.e820_ebda:
	; Entry 1: Reserved top-of-base-RAM (El Torito, FDC bounce, EBDA / MP 1.4)
	push ds
	mov ax, 0x40
	mov ds, ax
	xor eax, eax
	mov ax, [lowram_size]
	pop ds
	shl eax, 10			; Base = lowram_size * 1024 (0x0009EC00)
	mov dword [es:di + 0], eax
	mov edx, 0x000A0000
	sub edx, eax			; Length = 0xA0000 - base (0x00001400)
	mov dword [es:di + 8], edx
	mov dword [es:di + 16], 2	; Type 2 = Reserved
	mov ebx, 2
	jmp .e820_done

.e820_rom:
	; Entry 2: Reserved system BIOS ROM hole (0xE0000..0xFFFFF)
	mov dword [es:di + 0], 0x000E0000
	mov dword [es:di + 8], 0x00020000
	mov dword [es:di + 16], 2	; Type 2 = Reserved
	mov ebx, 3
	jmp .e820_done

.e820_ext_ram:
	; Entry 3: Extended RAM above 1 MB (computed dynamically from CMOS 0x34/0x35)
	xor eax, eax
	mov al, 0x35
	call int15_cmos_read
	mov ah, al
	mov al, 0x34
	call int15_cmos_read
	test ax, ax
	jz .e820_ext_le16m
	shl eax, 16			; 64 KB blocks above 16 MB -> bytes
	add eax, 0x00F00000		; + 15 MB (1 MB .. 16 MB)
	adc dword [es:di + 12], 0
	jmp .e820_ext_store
.e820_ext_le16m:
	xor eax, eax
	mov al, 0x18
	call int15_cmos_read
	mov ah, al
	mov al, 0x17
	call int15_cmos_read
	shl eax, 10			; 1 KB blocks above 1 MB -> bytes
.e820_ext_store:
	mov dword [es:di + 0], 0x00100000
	mov dword [es:di + 8], eax
	mov dword [es:di + 16], 1	; Type 1 = Usable RAM
	mov ebx, 4

.e820_done:
	pop edx
	mov eax, 0x534D4150		; 'SMAP'
	mov ecx, 20
	clc
	jmp iret_carry

.e820_err:
	mov ah, 0x86
	stc
	jmp iret_carry
cpu 8086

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

; [IBM-PCAT] Extended Memory Block Move (INT 15h AH=87h)
; Required by LILO/SYSLINUX to copy kernel/initrd images above 1 MB.
; In:  CX = 16-bit word count, ES:SI = 6-entry GDT (+0x10 src, +0x18 dst)
; Out: AH = 00h, CF = 0 on success
cpu 386
int15_block_move:
	test cx, cx
	jz .bm_done
	pushfd
	cli
	pushad
	push ds
	push es
	movzx ecx, cx

	; Extract 32-bit linear source base from ES:SI+0x10
	movzx ebx, byte [es:si+0x17]
	shl ebx, 8
	mov bl, [es:si+0x14]
	shl ebx, 16
	mov bx, [es:si+0x12]

	; Extract 32-bit linear destination base from ES:SI+0x18
	movzx edx, byte [es:si+0x1F]
	shl edx, 8
	mov dl, [es:si+0x1C]
	shl edx, 16
	mov dx, [es:si+0x1A]

	; Enable A20 temporarily via Fast A20 Port 92h (preserve state, mask reset bit)
	in al, 0x92
	push ax
	and al, 0xFE
	or al, 0x02
	out 0x92, al

	; Build 2-entry GDT (null + flat 4 GB RW data at 0x08) and save caller GDTR on stack
	push bp
	mov bp, sp
	sub sp, 28
	xor eax, eax
	mov [bp-28], eax		; saved GDTR (6 bytes at bp-28..bp-23)
	mov [bp-24], ax
	sgdt [bp-28]
	mov [bp-16], eax		; null descriptor (bp-16..bp-9)
	mov [bp-12], eax
	mov dword [bp-8], 0x0000FFFF	; flat 4 GB RW data descriptor (bp-8..bp-1)
	mov dword [bp-4], 0x00CF9200

	xor eax, eax
	mov ax, ss
	shl eax, 4
	movzx edi, bp
	sub edi, 16
	add eax, edi			; linear base of temp GDT
	mov word [bp-22], 15		; GDTR limit (2 * 8 - 1)
	mov [bp-20], eax		; GDTR base

	lgdt [bp-22]
	mov eax, cr0
	or al, 0x01			; briefly enter protected mode to load 4 GB limits
	mov cr0, eax
	mov ax, 0x08
	mov ds, ax
	mov es, ax
	mov eax, cr0
	and al, 0xFE			; return to unreal mode (4 GB limits retained)
	mov cr0, eax

	mov esi, ebx
	mov edi, edx
	cld
	a32 rep movsw

	lgdt [bp-28]			; restore caller GDTR
	mov sp, bp
	pop bp

	pop ax
	and al, 0xFE			; never trigger fast reset
	out 0x92, al

	pop es
	pop ds
	popad
	popfd
.bm_done:
	xor ah, ah
	jmp iret_carry_off
cpu 8086

