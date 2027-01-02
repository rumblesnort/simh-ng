; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
cpu 8086

%include "config.inc"

%include "ioports.inc"


	org 0

[BITS 16]
image_start:

; BIOS parameter block
; Do not move!
%include "data/biosdata.asm"

	align 8
;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;
; Entry point
;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;
start:
	; For real 286+ CS register is normalized here
	; So address will be 0x000F0000 instead of 0xFFFF0000

	cli
	cld

	; Setup segments
	mov ax, 0x40
	mov ds, ax

%if (USE_PMODE_EXIT == 1)
	; Check if this restart is just an exit from protected mode
	; and we need to resume execution of user program
	mov ax, [pmode_exit_cs]
	or ax, [pmode_exit_ip]
	jz normal_restart

	; Zero values or the system will not restart properly
	mov word [pmode_exit_cs], 0
	mov word [pmode_exit_ip], 0

	; Check NVRAM for a protected mode exit flag
	mov al, 0x0F
	out 0x70, al
	jmp $+2
	in al, 0x71
	cmp al, 0x5
	je pmode_exit
	cmp al, 0xA
	jne normal_restart

pmode_exit:
	; Resume execution in real mode	
	push word [pmode_exit_cs]
	push word [pmode_exit_ip]
	retf

normal_restart:
%endif

	; Send '1' to debug port to notify that BIOS and debug console both working
	mov al, '1'
	out DEBUG_UART, al

%if (USE_DEBUG_UART == 1)
	; Use simplified setup due to lack of space
	; Configure COM1 (0x3F8) to 115200 8n1
	; Note that we should not read RAM now so no stack is available here!
	mov dx, 0x3fb
	mov al, 0x83    ; DLAB on + 8n1
	out dx, al

	mov dx, 0x3f8
	mov al, 0x01    ; Latch low
	out dx, al

	mov dx, 0x3f9
	xor al, al      ; Latch high
	out dx, al

	mov dx, 0x3fb
	mov al, 0x03    ; DLAB off
	out dx, al

	mov dx, 0x3f9
	xor al, al      ; No interrupts
	out dx, al

uart_wait1:
	mov dx, 0x3fd   ; LSR
	in al, dx
	test al, 0x20   ; Ready?
	jz uart_wait1
	sub dx, 5
	mov al, '1'     ; Write '1'
	out dx, al
%endif

	; Setup stack
	xor ax, ax
	mov ss, ax
	mov sp, 0x400

	; Set FPGA / emulator video controller to text mode
	mov al, 3
	out PORT_VMODE, al

	; Set interrupt controller (PICs 8259) registers
%include "drivers/pic.asm"
	
	; Send '2' to debug port to notify that PIC initialized
	mov al, '2'
	out DEBUG_UART, al

	; Create an empty interrupt table
	xor ax, ax
	mov ds, ax
	mov es, ax
	xor di, di
	mov cx, 192
erase_ints2:
	mov ax, empty_int
	stosw
	mov ax, cs
	stosw
	loop erase_ints2

	; Fill used vectors
	mov word [0x00 * 4], int00
	mov word [0x01 * 4], int01
	mov word [0x02 * 4], int02
	mov word [0x03 * 4], int03
	mov word [0x04 * 4], int04
	mov word [0x05 * 4], int05
	mov word [0x06 * 4], int06
	mov word [0x07 * 4], int07
	mov word [0x08 * 4], int08
	mov word [0x09 * 4], int09
	mov word [0x0A * 4], empty_hw_int
	mov word [0x0B * 4], empty_hw_int
	mov word [0x0C * 4], int0c
	mov word [0x0D * 4], empty_hw_int
	mov word [0x0E * 4], empty_hw_int
	mov word [0x0F * 4], empty_hw_int
	mov word [0x10 * 4], int10
	mov word [0x11 * 4], int11
	mov word [0x12 * 4], int12
	mov word [0x13 * 4], int13
	mov word [0x14 * 4], int14
	mov word [0x15 * 4], int15
	mov word [0x16 * 4], int16
	mov word [0x17 * 4], int17
	mov word [0x19 * 4], int19
	mov word [0x1A * 4], int1a
	mov word [0x1D * 4], video_init_table
	mov word [0x1E * 4], int1e
	mov word [0x41 * 4], int41
	; Slave PIC hardware IRQs (IRQ 8-15 -> INT 70h-77h) must EOI both PICs
	mov word [0x70 * 4], empty_slave_hw_int
	mov word [0x71 * 4], empty_slave_hw_int
	mov word [0x72 * 4], empty_slave_hw_int
	mov word [0x73 * 4], empty_slave_hw_int
	mov word [0x74 * 4], int74_mouse
	mov word [0x75 * 4], empty_slave_hw_int
	mov word [0x76 * 4], int76_hdd
	mov word [0x77 * 4], empty_slave_hw_int

	; Set CGA glyph table address
	mov word [0x43 * 4 + 2], 0xF000
	mov word [0x43 * 4], 0xFA6E

	; Copy BIOS data
	mov ax, 0x0000
	mov es, ax
	mov di, 0x400
	mov ax, cs
	mov ds, ax
	mov si, bios_data
	mov cx, 0x100 + bios_data_end - bios_data + 1
	rep movsb

	; Install clean-room 2 KB VGA Option ROM header at 0xC0000 (PCI Local Bus
	; Spec §6.3.3.1 / VBE 2.0) so Xorg libint10 / vesa_drv.so detects V_BIOS
	; and routes INT 10h through C000:0010 -> F000:int10.
	mov ax, 0xC000
	mov es, ax
	xor di, di
	xor ax, ax
	mov cx, 1024
	rep stosw
	mov word [es:0x0000], 0xAA55	; Option ROM signature
	mov byte [es:0x0002], 0x04	; Size = 4 x 512 = 2048 bytes
	mov byte [es:0x0003], 0xCB	; RETF (clean POST entry point)
	mov byte [es:0x0010], 0xEA	; JMP FAR 0xF000:int10
	mov word [es:0x0011], int10
	mov word [es:0x0013], 0xF000
	mov word [es:0x0018], 0x0040	; Offset to PCI Data Structure ("PCIR")
	mov word [es:0x0040], 'PC'
	mov word [es:0x0042], 'IR'
	mov word [es:0x0044], 0x5333	; Vendor ID: S3
	mov word [es:0x0046], 0x8811	; Device ID: Trio64V+
	mov word [es:0x004A], 0x0018	; Structure length (24 bytes)
	mov byte [es:0x004F], 0x03	; Base class 0x03 (Display / VGA)
	mov word [es:0x0050], 0x0004	; Image length (4 x 512 bytes)
	mov word [es:0x0052], 0x0001	; Code revision
	mov byte [es:0x0055], 0x80	; Last image indicator
	xor si, si
	xor bl, bl
	mov cx, 2047
.vbios_cksum:
	add bl, [es:si]
	inc si
	loop .vbios_cksum
	neg bl
	mov [es:0x07FF], bl
	; Point IVT INT 10h to C000:0010 trampoline (standard VGA ROM location)
	xor ax, ax
	mov es, ax
	mov word [es:0x10 * 4], 0x0010
	mov word [es:0x10 * 4 + 2], 0xC000

	; Display 'R' on the left top corner of the screen
	mov ax, 0xB800
	mov ds, ax
	mov word [0], 0x0F00 + 'R'

	; Send '3' to debug port to notify that all going ok
	mov al, '3'
	out DEBUG_UART, al


	;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;
	; Before this point there were only writes to RAM                  ;
	; Now we should try to read                                        ;
	                                                                   ;
	; If your RAM controller is not working properly                   ;
	; or add-on ROM chips generate an error                            ;
	; you will see "123" in the debug console and 'R' in the left top  ;
	; corner of the screen and the system will hang or restart         ;
	;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;


	; Scan 2 KB-aligned Option ROMs (0xC0000..0xEFFFF) with checksum validation
%if (USE_ADDON_ROMS == 1)
%if (BOARD_HAS_OPTROM_SCAN == 1)
	call optrom_scan
%endif
%endif

	; Send '4' to debug port to notify that we are going to use
	; stack, interrupts and read from RAM
	mov al, '4'
	out DEBUG_UART, al

	; Set the text mode normal way	
	mov ax, 3
	int 0x10

	; Send '5' to debug port to notify that RAM is working properly
	mov al, '5'
	out DEBUG_UART, al

	call i8042_init

	mov al, 13
	out DEBUG_UART, al
	mov al, 10
	out DEBUG_UART, al

	; Display clean-room OpenVBIOS + 6-line ASCII S-Diamond BIOS POST banner
	call print_post_banner

	; Enable A31..A20 lines
	call a20_enable

	; Check BIOS parameter block alignment
%if ((check_size - bios_data) != 0xA8)
%error BIOS parameter block data offset detected!
%endif

	; Initialize COM-port
	; mov ax, 0
	; int 0x14
                             
	mov al, 13
	call putchv
	mov al, 10
	call putchv


%if (RAM_TEST == 1)
	; Perform 0 - 640 KB RAM test
	; Can be runned several times
	mov bp, 17171
begin_memory_test:
	push bp
	call memory_test
	pop bp
	add bp, 52371

%if (CONTINUOUS_RAM_TEST == 1)
	jmp begin_memory_test
%endif

	mov al, 13
	call putchv
	mov al, 10
	call putchv
%endif


	; Timer 1: 15 us / 0x12
	; We don't need old-style timer DRAM regeneration so will use default value
	mov al, 0x54
	out 0x43, al
	mov al, 0x12
	out 0x41, al
	mov al, 0x00
	out 0x41, al
	mov al, 0x40
	out 0x43, al

	; Timer 2: 1 ms / 0x4A9
	; Can be programmed to 2 or 4 KHz to produce loud beeps
	mov al, 0xB6
	out 0x43, al
	mov al, 0xA9
	out 0x42, al
	mov al, 0x04
	out 0x42, al
	mov al, 0x40
	out 0x43, al

	; Timer 0: 55 ms / 0xFFFF
	; System timer connected to IRQ0
	mov al, 0x36
	out 0x43, al
	mov al, 0
	out 0x40, al
	out 0x40, al

	;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;

	mov ax, 0x0000
	mov es, ax

%if (RUN_ROM_BASIC == 1)
	jmp (0xF600):0
%endif


%if (CLEAR_HMA)
	; Need to clear HMA
	mov ax, 0xFFFF
	mov es, ax
	mov di, 0x10
	mov cx, 32768 - 8
	xor ax, ax
	rep stosw
%endif

	; Clear any stale El Torito floppy emulation state before probing boot devices
	push ds
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	mov byte [0], 0
	pop ds

	; Attempt boot in CMOS Setup Boot Order (0=HDD>CD>FD, 1=CD>HDD>FD, 2=FD>HDD>CD)
	; When NOFASTBOOT is active, present <DEL> Setup entry window before boot.
%if (BOARD_HAS_CMOS_SETUP == 1)
	call cmos_is_fastboot
	jnz .skip_setup_wait
	; NOFASTBOOT: brief counting RAM display (skippable via ESC) + <DEL> window
	mov si, msg_press_del
	call putsv
	sti
	push ds
	mov ax, 0x0040
	mov ds, ax
	mov bx, [0x6C]			; BDA ticks_low start
.del_wait:
	mov ah, 0x01
	int 0x16
	jz .del_chk_tick
	xor ah, ah
	int 0x16
	cmp ah, 0x53			; <DEL> scancode?
	je .enter_setup
	cmp al, 0x1B			; <ESC> skips wait immediately
	je .del_skip
	jmp .del_chk_tick
.enter_setup:
	pop ds
	call bios_setup_entry
	jmp .skip_setup_wait
.del_chk_tick:
	mov ax, [0x6C]
	sub ax, bx
	cmp ax, 28			; ~1.5s window at 18.2 Hz
	jb .del_wait
.del_skip:
	pop ds
.skip_setup_wait:
%endif

	mov si, msg_bootsector
	call putsv

	; Read configured boot order (0=HDD>CD>FD, 1=CD>HDD>FD, 2=FD>HDD>CD)
%if (BOARD_HAS_CMOS_SETUP == 1)
	call cmos_get_boot_order
%else
	mov al, 2
%endif
	cmp al, 0
	je .order_hdd
	cmp al, 1
	je .order_cd
	; Default order 2: FD -> HDD -> CD
	call .try_fd
	jnc .boot_loaded
	call .try_hdd
	jnc .boot_loaded
	call .try_cd
	jnc .boot_loaded
	jmp .no_boot_device
.order_hdd:
	call .try_hdd
	jnc .boot_loaded
	call .try_cd
	jnc .boot_loaded
	call .try_fd
	jnc .boot_loaded
	jmp .no_boot_device
.order_cd:
	call .try_cd
	jnc .boot_loaded
	call .try_hdd
	jnc .boot_loaded
	call .try_fd
	jnc .boot_loaded
	jmp .no_boot_device

.try_fd:
	xor ax, ax
	mov es, ax
	mov bx, 0x7C00
	mov ax, 0x0201
	mov dx, 0x0000
	mov cx, 1
	int 0x13
	jc .try_fail
	cmp word [es:0x7DFE], 0xAA55
	jne .try_fail
	cmp word [es:0x7C00], 0x0000	; Skip data-only boot sector with no boot code
	je .try_fail
	clc
	ret
.try_hdd:
	xor ax, ax
	mov es, ax
	mov bx, 0x7C00
	mov ax, 0x0201
	mov dx, 0x0080
	mov cx, 1
	int 0x13
	jc .try_fail
	cmp word [es:0x7DFE], 0xAA55
	jne .try_fail
	cmp word [es:0x7C00], 0x0000	; Skip data-only boot sector with no boot code
	je .try_fail
	clc
	ret
.try_fail:
	stc
	ret
.try_cd:
	; El Torito CD-ROM boot (DL=0xE0) using scratch segment 0x0800 [ELTORITO]
	mov ax, 0x0800
	mov es, ax
	xor bx, bx
	xor dx, dx
	mov ax, 17			; Primary/Boot Volume Descriptor at LBA 17
	call atapi_read_sector
	jc .try_fail
	cmp word [es:0x01], 0x4443	; 'CD'
	jne .try_fail
	cmp word [es:0x03], 0x3030	; '00'
	jne .try_fail
	cmp word [es:0x07], 0x4C45	; 'EL'
	jne .try_fail
	mov ax, [es:0x47]		; Boot Catalog LBA low16
	mov dx, [es:0x49]		; Boot Catalog LBA high16
	xor bx, bx
	call atapi_read_sector
	jc .try_fail
	cmp byte [es:0x20], 0x88	; Bootable entry?
	jne .try_fail
	; [ELTORITO] Check boot media type (0=no emulation, 1=1.2M, 2=1.44M, 3=2.88M)
	mov bl, [es:0x21]
	and bl, 0x0F
	cmp bl, 1
	jb .cd_no_emul
	cmp bl, 3
	ja .cd_no_emul
	; Floppy emulation: record state at 0x9F60:0000 and load sector 0 (512B) to 0000:7C00
	mov ax, [es:0x28]		; Boot image LBA low16
	mov dx, [es:0x2A]		; Boot image LBA high16
	push ds
	mov cx, ELTORITO_STATE_SEG
	mov ds, cx
	mov byte [0], 1			; active = 1
	mov byte [1], bl		; media type (1/2/3)
	mov byte [2], 18		; default 1.44M: 18 spt
	cmp bl, 1
	jne .et_chk_288
	mov byte [2], 15		; 1.2M: 15 spt
	jmp .et_spt_ok
.et_chk_288:
	cmp bl, 3
	jne .et_spt_ok
	mov byte [2], 36		; 2.88M: 36 spt
.et_spt_ok:
	mov byte [3], 2			; heads = 2
	mov word [4], 80		; cylinders = 80
	mov [6], ax			; base CD LBA low16
	mov [8], dx			; base CD LBA high16
	pop ds
	; Read first 2048-byte CD sector into 0x9EE0:0000 and copy first 512B to 0000:7C00
	push ax
	mov ax, ELTORITO_BUF_SEG
	mov es, ax
	xor bx, bx
	pop ax
	call atapi_read_sector
	jc .cd_emul_fail
	push ds
	push es
	push si
	push di
	mov ax, ELTORITO_BUF_SEG
	mov ds, ax
	xor si, si
	xor ax, ax
	mov es, ax
	mov di, 0x7C00
	mov cx, 256
	cld
	rep movsw
	pop di
	pop si
	pop es
	pop ds
	mov dx, 0x0000			; Boot emulated floppy as DL=0x00
	clc
	ret
.cd_emul_fail:
	push ds
	mov cx, ELTORITO_STATE_SEG
	mov ds, cx
	mov byte [0], 0
	pop ds
	stc
	ret
.cd_no_emul:
	mov cx, [es:0x26]		; 512-byte sector count
	add cx, 3
	shr cx, 1
	shr cx, 1			; CD 2048-byte sectors = (sec_cnt + 3) / 4
	or cx, cx
	jnz .cd_cnt_ok
	mov cx, 1
.cd_cnt_ok:
	mov ax, [es:0x28]		; Boot image LBA low16
	mov dx, [es:0x2A]		; Boot image LBA high16
	push cx
	xor bx, bx
	mov es, bx
	mov bx, 0x7C00
	pop cx
.cd_load_loop:
	call atapi_read_sector
	jc .try_fail
	add ax, 1
	adc dx, 0
	push ax
	mov ax, es
	add ax, 0x0080			; advance 2048 bytes via ES
	mov es, ax
	pop ax
	loop .cd_load_loop
	mov dx, 0x00E0
	clc
	ret

.no_boot_device:
	; [IBM-PCAT] Never jump to stale 0000:7C00 when all boot media fail.
	mov si, msg_no_boot_device
	call putsv
	int 0x18
.halt_noboot:
	sti
	hlt
	jmp .halt_noboot

.boot_loaded:
	push dx			; save actual boot drive in DL for 0000:7C00

	xor ax, ax
	mov es, ax
	mov ds, ax

	; Display on screen first bytes and boot signature of the received data
	; If all ok you will see something like FA33C08E...55AA on screen
	; and in the debug console
	mov si, 0x7C00
	lodsb

	call print_hexv
	lodsb
	call print_hexv
	lodsb
	call print_hexv
	lodsb
	call print_hexv
	mov al, '.'
	call putchv
	mov al, '.'
	call putchv
	mov al, '.'
	call putchv
	mov si, 0x7DFE
	lodsb
	call print_hexv
	lodsb
	call print_hexv

	mov si, msg_crlf
	call putsv

	; Enable interrupts
	mov al, 0x20
	out 0x20, al
	sti

%if (LEAVE_A20_ENABLED != 1)
	; Disable A20
	call a20_disable
%endif

	; Set general register default values (restore actual boot drive in DL)
	pop dx
	xor ax, ax
	xor bx, bx
	xor cx, cx
	xor si, si
	xor di, di
	xor bp, bp

	; Start OS
	jmp (0x0000):0x7C00

%include "console.asm"

; Memory test
; In:
;   BP - random value

%if (RAM_TEST == 1)
memory_test:
	mov si, msg_testingmemory
	call putsv

	cli

	xor di, di
	mov ds, di
	mov di, 0x800
	mov bx, bp
memory_test_fill:
	mov [di], bx
	add bx, 531
	add di, 2
	jnz memory_test_fill
	xor di, di
	mov ax, ds
	add ax, 0x1000
	mov ds, ax

	cmp ax, 0xA000
	jnz memory_test_fill

	xor di, di
	mov ds, di
	mov di, 0x800
	mov bx, bp
memory_test_cmp:
	cmp bx, [di]
	jne memory_test_fail
	add bx, 531
	add di, 2
	jnz memory_test_cmp

	mov ax, ds
	add ax, 0x1000
	mov ds, ax

	push bx
	push ds

	mov si, msg_testingmemory
	call putsv

	pop ds
	push ds

	mov ax, ds
	xor dx, dx
	mov bx, 64
	div bx
	call print_u16v

	mov si, msg_kbok
	call putsv

	pop ds
	pop bx

	mov ax, ds
	xor di, di
	cmp ax, 0xA000
	jnz memory_test_cmp

	ret

memory_test_fail:
	mov al, 'F'
	out DEBUG_UART, al
	mov si, msg_memorytestfailed
	call putsv
	cli
	jmp $
%endif


; Interrupt return with Z or C flag set/reset
iret_carry_on:
	stc
iret_carry:
	push bp
	mov bp, sp
	jnc iret_carry_off1
	or word [bp+6], 1
	pop bp
	iret
iret_carry_off1:
	and word [bp+6], 0xFFFE
	pop bp
	iret
iret_carry_off:
	clc
	jmp iret_carry

iret_zero:
	push bp
	mov bp, sp
	jnz iret_zero_off1
	or word [bp+6], 0x40
	pop bp
	iret
iret_zero_off1:
	and word [bp+6], 0xFFBF
	pop bp
	iret

;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;
; Interrupts
;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;

empty_hw_int:
	push ax
	mov al, 0x20
	out 0x20, al
	pop ax
	iret

empty_slave_hw_int:
	push ax
	mov al, 0x20
	out 0xA0, al
	out 0x20, al
	pop ax
	iret

empty_int:
	iret

; INT 76h - IRQ 14 primary IDE completion.  [IBM-PCAT] sets the BIOS data
; area HDD-done flag 0040:008Eh = FFh and EOIs slave + master PICs.
int76_hdd:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [0x8E], 0xFF
	mov al, 0x20
	out 0xA0, al
	out 0x20, al
	pop ds
	pop ax
	iret

%include "isr/traps.asm"

%include "isr/int08_timer.asm"
%include "isr/int09_keyboard.asm"
%include "isr/int0c_comm.asm"
%include "isr/int10_video.asm"
%include "isr/int11.asm"
%include "isr/int12.asm"
%include "isr/int13_disk.asm"
%include "isr/int14_comm.asm"
%include "isr/int15_at.asm"
%include "isr/int16_keyboard.asm"
%include "isr/int17.asm"
%include "isr/int19.asm"
%include "isr/int1a_rtc.asm"

%include "drivers/i8042.asm"
%include "drivers/optrom.asm"
%include "drivers/setup.asm"

; Clean-room POST banner: dynamic OpenVBIOS VRAM (KB) + 6-line S-Diamond + live CPU count
print_post_banner:
	push ax
	push bx
	push cx
	push dx
	push si

	mov si, msg_vbios_1
	call putsv
	mov dx, 0x01CE
	mov ax, 0x000A			; VBE_DISPI_INDEX_VIDEO_MEMORY_64K
	out dx, ax
	mov dx, 0x01CF
	in ax, dx
	test ax, ax
	jnz .vram_ok
	mov ax, 256			; Fallback: 16384 KB (256 x 64 KB)
.vram_ok:
	mov cl, 6
	shl ax, cl			; 64 KB blocks -> KB
	call print_u16v
	mov si, msg_vbios_2
	call putsv

	mov si, msg_reset
	call putsv

	; Dynamic CPU topology from CMOS 0x5F (extra CPUs = NCPUS - 1)
	mov al, 0x5F
	out 0x70, al
	in al, 0x71
	or al, al
	jz .cpu_up
	mov si, msg_cpu_dual
	jmp .cpu_print
.cpu_up:
	mov si, msg_cpu_single
.cpu_print:
	call putsv

%if (BOARD_HAS_CMOS_SETUP == 1)
	call print_hw_summary
%endif

	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	ret

; BIOS messages
msg_vbios_1:
	db "simh-ng OpenVBIOS - S3 Trio64V+ (86C765) Compatible V1.0", 13, 10
	db "VBE 2.0 Compliant  --  ", 0

msg_vbios_2:
	db " KB DRAM Installed", 13, 10, 13, 10, 0

msg_reset:
	db "     ______     simh-ng Clean-Room BIOS V1.0 (", BOARD_ID_NAME, ")", 13, 10
	db "   /###/\###\   (C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)", 13, 10
	db "  |###|\_ \##|  Licensed under the BSD 3-Clause License", 13, 10
	db "  |###\ _\/##|  SPDX-License-Identifier: BSD-3-Clause", 13, 10
	db "   \###\/###/   Upstream SIMH components MIT licensed.", 13, 10
	db "     ------     CPU: ", 0

msg_cpu_dual:
	db BOARD_CPU_DUAL_STR, 13, 10, 0

msg_cpu_single:
	db BOARD_CPU_SINGLE_STR, 13, 10, 0

msg_ok:
	db "OK", 13, 10, 0

msg_crlf:
	db 13, 10, 0

msg_testingmemory:
	db 13, "Testing RAM: ", 0

msg_memorytestfailed:
	db 13, 10, "RAM test FAILED", 13, 10, "System halted", 0

msg_kbok:
	db " KB OK   ", 0

msg_bootsector:
	db 13, 10, "Boot sector: ", 0

msg_no_boot_device:
	db 13, 10, "No bootable device found.", 13, 10, 0

msg_failed:
	db 'failed', 0

; Tables
int1e:
	db 0xDF ; Step rate 2ms, head unload time 240ms
	db 0x02 ; Head load time 4 ms, non-DMA mode 0
	db 0x25 ; Byte delay until motor turned off
	db 0x02 ; 512 bytes per sector
floppy_sectors_per_track:
	db 18	; 18 sectors per track (1.44MB)
	db 0x1B ; Gap between sectors for 3.5" floppy
	db 0xFF ; Data length (ignored)
	db 0x54 ; Gap length when formatting
	db 0xF6 ; Format filler byte
	db 0x0F ; Head settle time (1 ms)
	db 0x08 ; Motor start time in 1/8 seconds


video_static_table:
	; https://dos4gw.org/VGA_Static_Functionality_Table
	db 0x7f ; bits 0 .. 7 = modes 00h .. 07h supported
	db 0xff ; bits 0 .. 7 = modes 08h .. 0fh supported
	db 0x0f ; bits 0 .. 3 = modes 10h .. 13h supported
	dd 0 	; IBM reserved
	db 0x07 ; scan lines suppported: bit 0 = 200, 1 = 350, 2 = 400
	db 0x08 ; font blocks available in text mode (4 = EGA, 8 = VGA)
	db 0x02 ; maximum active font blocks in text mode (2 = EGA ��� VGA)
	db 0xfd ; misc support flags
	db 0x08	; misc capabilities (DCC support)
	dw 0x00 ; reserved
	db 0x3C	; save pointer function flags
	db 0x00 ; reserved 

video_init_table:
	; https://dos4gw.org/Video_Initialization_Table
abRegs40x25:
	db 0x39, 0x28, 0x2d, 0x10, 0x1f, 0x06, 0x19, 0x1c, 0x02, 0x07, 0x66, 0x07, 0x00, 0x00, 0x00, 0x00
abRegs80x25:
	db 0x72, 0x50, 0x5a, 0x10, 0x1f, 0x06, 0x19, 0x1c, 0x02, 0x07, 0x66, 0x07, 0x00, 0x00, 0x00, 0x00
abRegsGfx:
	db 0x39, 0x28, 0x2d, 0x10, 0x7f, 0x06, 0x64, 0x70, 0x02, 0x07, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00
abRegsMono:
	db 0x72, 0x50, 0x5a, 0x10, 0x1f, 0x06, 0x19, 0x1c, 0x02, 0x07, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00
	; wSize40x25
	dw 0x3E8
	; wSize80x25
	dw 0x7d0
	; wSizeLoRes
	dw 0x3e80
	; wSizeHiRes
	dw 0x3e80
	; abClmCnts (Text columns in each mode)
	db 0x28, 0x28, 0x50, 0x50, 0x28, 0x28, 0x50, 0x00
	; abModeCodes (port 3d8 values for each mode)
	db 0x0c, 0x08, 0x02, 0x09, 0x0a, 0x0e, 0x1a, 0x00 


%if (NO_CGA_GLYPHS != 1)
; CGA 8x8 font
; Do not move! Need to be placed in 0xFFA6E
	times ROM_SIZE - 8192 + 0x1A6E - $ + image_start db 0x90

%include "data/cgafont.asm"

%endif

int41:
	; Hard disk parameter table (fixed disk 0 FDPT, [IBM-PCAT] / [RBIL] INT 41h)
	; Fields +0 (cylinders) and +2 (heads) are actual counts, not "minus 1".
	; 1024 * 16 * 63 * 512 = 528482304 bytes = 504 MB
hdd_cyls:
	dw HDD_CYLINDERS	; Number of cylinders
hdd_heads:
	db HDD_HEADS		; Number of heads
	dw 0                    ; Starting reduced-write current cylinder
	dw 0                    ; Starting write precompensation cylinder
	db 0                    ; Maximum ECC data burst length
	db 0xC0                 ; Disable retries (bit 7), Disable ECC (bit 6)
	db 0                    ; Standard timeout value
	db 0                    ; Timeout value for format drive
	db 0                    ; Timeout value for check drive
	dw 0                    ; Reserved
hdd_sectors:
	db HDD_SECTORS		; Sectors per track
	db 0


	; Fill unused area with NOPs
	times ROM_SIZE - 16 - $ + image_start db 0x90

bootentry:
	jmp (START_SEGMENT):start
	db	"08/29/87"
	db	0x00
	db	0xFC		; Machine type (XT)
	db	0x55		; Checksum
