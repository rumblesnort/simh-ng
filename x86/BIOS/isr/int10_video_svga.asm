; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Clean-room VESA VBE 2.0 BIOS Extension (INT 10h AH=4Fh)
; Supports 4:3, 16:9, and 16:10 / Retina XDR modes up to 2560x1600 (4/8/16/32 bpp)
; backed by Bochs VBE Dispi (0x01CE/0x01CF) and 16 MB PCI LFB at 0xE0000000.
; Reference: VESA BIOS Extension (VBE) Core Functions Standard v2.0.

svga_modes:
	dw 0x0102		; 800x600   x 4bpp (16-color planar)
	dw 0x0101		; 640x480   x 8bpp
	dw 0x0103		; 800x600   x 8bpp
	dw 0x0105		; 1024x768  x 8bpp
	dw 0x0107		; 1280x1024 x 8bpp
	dw 0x0111		; 640x480   x 16bpp (RGB565)
	dw 0x0112		; 640x480   x 32bpp (XRGB8888)
	dw 0x0114		; 800x600   x 16bpp (RGB565)
	dw 0x0115		; 800x600   x 32bpp (XRGB8888)
	dw 0x0117		; 1024x768  x 16bpp (RGB565)
	dw 0x0118		; 1024x768  x 32bpp (XRGB8888)
	dw 0x011A		; 1280x1024 x 16bpp (RGB565)
	dw 0x011B		; 1280x1024 x 32bpp (XRGB8888)
	dw 0x011C		; 1600x1200 x 8bpp
	dw 0x011E		; 1600x1200 x 16bpp (RGB565)
	dw 0x011F		; 1600x1200 x 32bpp (XRGB8888)
	dw 0x0140		; 1920x1080 x 8bpp
	dw 0x0141		; 1920x1080 x 16bpp (RGB565)
	dw 0x0142		; 1920x1080 x 32bpp (XRGB8888)
	dw 0x0143		; 1280x720  x 16bpp (RGB565)
	dw 0x0144		; 1280x720  x 32bpp (XRGB8888)
	dw 0x0145		; 1600x900  x 16bpp (RGB565)
	dw 0x0146		; 1600x900  x 32bpp (XRGB8888)
	dw 0x0147		; 1152x720  x 16bpp (16:10 Retina)
	dw 0x0148		; 1152x720  x 32bpp (16:10 Retina)
	dw 0x0149		; 1312x848  x 16bpp (Retina XDR)
	dw 0x014A		; 1312x848  x 32bpp (Retina XDR)
	dw 0x014B		; 1440x900  x 16bpp (16:10 Retina)
	dw 0x014C		; 1440x900  x 32bpp (16:10 Retina)
	dw 0x014D		; 1496x967  x 16bpp (Retina XDR)
	dw 0x014E		; 1496x967  x 32bpp (Retina XDR)
	dw 0x014F		; 1680x1050 x 16bpp (16:10 Retina)
	dw 0x0150		; 1680x1050 x 32bpp (16:10 Retina)
	dw 0x0151		; 1728x1080 x 16bpp (16:10 Retina)
	dw 0x0152		; 1728x1080 x 32bpp (16:10 Retina)
	dw 0x0153		; 1728x1117 x 16bpp (Retina XDR 16" default)
	dw 0x0154		; 1728x1117 x 32bpp (Retina XDR 16" default)
	dw 0x0155		; 1920x1200 x 16bpp (16:10 WUXGA)
	dw 0x0156		; 1920x1200 x 32bpp (16:10 WUXGA)
	dw 0x0157		; 2056x1329 x 16bpp (Retina XDR 16" More Space)
	dw 0x0158		; 2056x1329 x 32bpp (Retina XDR 16" More Space)
	dw 0x0159		; 2560x1600 x 16bpp (16:10 WQXGA)
	dw 0x015A		; 2560x1600 x 32bpp (16:10 WQXGA)
	dw 0x0207		; 1152x864  x 8bpp  (S3 Trio64V+ extended)
	dw 0x0211		; 1152x864  x 16bpp (S3 Trio64V+ extended)
	dw 0xFFFF

; Mode descriptor table: 10 bytes per entry
;   +0: mode (dw), +2: width (dw), +4: height (dw), +6: pitch (dw), +8: bpp (db), +9: model (db)
;   model: 3 = 4-plane planar, 4 = packed 8bpp, 6 = direct color (16/32bpp)
svga_mode_table:
	dw 0x0102,  800,  600,  100
	db 4,  3
	dw 0x0101,  640,  480,  640
	db 8,  4
	dw 0x0103,  800,  600,  800
	db 8,  4
	dw 0x0105, 1024,  768, 1024
	db 8,  4
	dw 0x0107, 1280, 1024, 1280
	db 8,  4
	dw 0x0111,  640,  480, 1280
	db 16, 6
	dw 0x0112,  640,  480, 2560
	db 32, 6
	dw 0x0114,  800,  600, 1600
	db 16, 6
	dw 0x0115,  800,  600, 3200
	db 32, 6
	dw 0x0117, 1024,  768, 2048
	db 16, 6
	dw 0x0118, 1024,  768, 4096
	db 32, 6
	dw 0x011A, 1280, 1024, 2560
	db 16, 6
	dw 0x011B, 1280, 1024, 5120
	db 32, 6
	dw 0x011C, 1600, 1200, 1600
	db 8,  4
	dw 0x011E, 1600, 1200, 3200
	db 16, 6
	dw 0x011F, 1600, 1200, 6400
	db 32, 6
	dw 0x0140, 1920, 1080, 1920
	db 8,  4
	dw 0x0141, 1920, 1080, 3840
	db 16, 6
	dw 0x0142, 1920, 1080, 7680
	db 32, 6
	dw 0x0143, 1280,  720, 2560
	db 16, 6
	dw 0x0144, 1280,  720, 5120
	db 32, 6
	dw 0x0145, 1600,  900, 3200
	db 16, 6
	dw 0x0146, 1600,  900, 6400
	db 32, 6
	dw 0x0147, 1152,  720, 2304
	db 16, 6
	dw 0x0148, 1152,  720, 4608
	db 32, 6
	dw 0x0149, 1312,  848, 2624
	db 16, 6
	dw 0x014A, 1312,  848, 5248
	db 32, 6
	dw 0x014B, 1440,  900, 2880
	db 16, 6
	dw 0x014C, 1440,  900, 5760
	db 32, 6
	dw 0x014D, 1496,  967, 2992
	db 16, 6
	dw 0x014E, 1496,  967, 5984
	db 32, 6
	dw 0x014F, 1680, 1050, 3360
	db 16, 6
	dw 0x0150, 1680, 1050, 6720
	db 32, 6
	dw 0x0151, 1728, 1080, 3456
	db 16, 6
	dw 0x0152, 1728, 1080, 6912
	db 32, 6
	dw 0x0153, 1728, 1117, 3456
	db 16, 6
	dw 0x0154, 1728, 1117, 6912
	db 32, 6
	dw 0x0155, 1920, 1200, 3840
	db 16, 6
	dw 0x0156, 1920, 1200, 7680
	db 32, 6
	dw 0x0157, 2056, 1329, 4112
	db 16, 6
	dw 0x0158, 2056, 1329, 8224
	db 32, 6
	dw 0x0159, 2560, 1600, 5120
	db 16, 6
	dw 0x015A, 2560, 1600, 10240
	db 32, 6
	dw 0x0207, 1152,  864, 1152
	db 8,  4
	dw 0x0211, 1152,  864, 2304
	db 16, 6
	dw 0xFFFF		; terminator

svga_oem_str:
	db "SIMH-NG S3 Trio64V+ / VBE 2.0", 0

svga_info:
	db "VESA"
	dw 0x0200		; VBE 2.0
	dw svga_oem_str
	dw 0xF000
	dd 0			; Capabilities (6-bit DAC, VGA compatible)
	dw svga_modes
	dw 0xF000
	dw 256			; TotalMemory: 256 x 64 KB = 16 MB
	dw 0x0100		; OemSoftwareRev
	dw svga_oem_str
	dw 0xF000
	dw svga_oem_str
	dw 0xF000
	dw svga_oem_str
	dw 0xF000
svga_info_end:

; Lookup mode AX (masked with 0x0FFF) in svga_mode_table -> CS:SI, CF=0 if found
svga_find_mode:
	and ax, 0x0FFF
	mov si, svga_mode_table
.loop:
	cmp word [cs:si], 0xFFFF
	je .not_found
	cmp word [cs:si], ax
	je .found
	add si, 10
	jmp .loop
.found:
	clc
	ret
.not_found:
	stc
	ret

int10_svga:
	cmp ax, 0x4F05
	je int10_svga_select_window
	cmp ax, 0x4F00
	je int10_svga_query_support
	cmp ax, 0x4F01
	je int10_svga_get_mode_info
	cmp ax, 0x4F02
	je int10_svga_set_mode
	cmp ax, 0x4F03
	je int10_svga_get_mode
	cmp ax, 0x4F04
	je int10_svga_state_sr
	cmp ax, 0x4F06
	je int10_svga_scanline
	cmp ax, 0x4F07
	je int10_svga_disp_start
	cmp ax, 0x4F08
	je int10_svga_dac_fmt
	cmp ax, 0x4F09
	je int10_svga_palette

	mov ax, 0x014F
	jmp int10_done_no_update

; AX=4F00h: Return VBE Controller Information to ES:DI
; Per VBE 2.0 spec §4.3: buffer is 512 bytes ONLY if caller pre-filled "VBE2",
; otherwise buffer is 256 bytes (do not smash caller stack/heap!).
int10_svga_query_support:
	push cx
	push di
	mov cx, 128		; Default VBE 1.x buffer size: 256 bytes
	cmp word [es:di], 'VB'
	jne .clear_buf
	cmp word [es:di + 2], 'E2'
	jne .clear_buf
	mov cx, 256		; Caller requested VBE 2.0 (512-byte buffer)
.clear_buf:
	xor ax, ax
	rep stosw
	pop di
	push di
	push si
	mov si, svga_info
	mov cx, svga_info_end - svga_info
.copy:
	mov al, [cs:si]
	mov [es:di], al
	inc si
	inc di
	loop .copy
	pop si
	pop di
	pop cx
	mov ax, 0x004F
	jmp int10_done_no_update

; AX=4F01h: Return VBE Mode Information for CX to ES:DI
int10_svga_get_mode_info:
	push cx
	push dx
	push di
	push si

	mov ax, cx
	call svga_find_mode
	jc .fail

	push di
	xor ax, ax
	mov cx, 128
	rep stosw
	pop di

	; ModeAttributes: supported + color + graphics (+ LFB bit 7 for packed/direct)
	mov ax, 0x009B
	cmp byte [cs:si + 9], 3
	jne .attr_ok
	mov ax, 0x001B		; 4bpp planar: windowed only
.attr_ok:
	mov word [es:di + 0x00], ax
	mov byte [es:di + 0x02], 0x07	; WinAAttributes: relocatable + R/W
	mov byte [es:di + 0x03], 0x00	; WinBAttributes
	mov word [es:di + 0x04], 64	; WinGranularity (64 KB)
	mov word [es:di + 0x06], 64	; WinSize (64 KB)
	mov word [es:di + 0x08], 0xA000	; WinASegment
	mov word [es:di + 0x0A], 0x0000	; WinBSegment
	mov word [es:di + 0x0C], int10_svga_select_window_func
	mov word [es:di + 0x0E], 0xF000

	mov ax, [cs:si + 6]		; BytesPerScanLine
	mov word [es:di + 0x10], ax
	mov ax, [cs:si + 2]		; XResolution
	mov word [es:di + 0x12], ax
	mov ax, [cs:si + 4]		; YResolution
	mov word [es:di + 0x14], ax
	mov byte [es:di + 0x16], 8	; XCharSize
	mov byte [es:di + 0x17], 16	; YCharSize
	mov al, 1
	cmp byte [cs:si + 9], 3
	jne .planes_ok
	mov al, 4
.planes_ok:
	mov byte [es:di + 0x18], al	; NumberOfPlanes
	mov al, [cs:si + 8]		; BitsPerPixel
	mov byte [es:di + 0x19], al
	mov byte [es:di + 0x1A], 1	; NumberOfBanks
	mov al, [cs:si + 9]		; MemoryModel
	mov byte [es:di + 0x1B], al
	mov byte [es:di + 0x1C], 0	; BankSize
	mov byte [es:di + 0x1D], 1	; NumberOfImagePages
	mov byte [es:di + 0x1E], 1	; Reserved

	; Direct-color RGB masks/positions for 16bpp (RGB565) and 32bpp (XRGB8888)
	cmp byte [cs:si + 8], 16
	je .rgb16
	cmp byte [cs:si + 8], 32
	je .rgb32
	jmp .lfb
.rgb16:
	mov byte [es:di + 0x1F], 5	; RedMaskSize
	mov byte [es:di + 0x20], 11	; RedFieldPosition
	mov byte [es:di + 0x21], 6	; GreenMaskSize
	mov byte [es:di + 0x22], 5	; GreenFieldPosition
	mov byte [es:di + 0x23], 5	; BlueMaskSize
	mov byte [es:di + 0x24], 0	; BlueFieldPosition
	mov byte [es:di + 0x25], 0	; RsvdMaskSize
	mov byte [es:di + 0x26], 0	; RsvdFieldPosition
	jmp .lfb
.rgb32:
	mov byte [es:di + 0x1F], 8	; RedMaskSize
	mov byte [es:di + 0x20], 16	; RedFieldPosition
	mov byte [es:di + 0x21], 8	; GreenMaskSize
	mov byte [es:di + 0x22], 8	; GreenFieldPosition
	mov byte [es:di + 0x23], 8	; BlueMaskSize
	mov byte [es:di + 0x24], 0	; BlueFieldPosition
	mov byte [es:di + 0x25], 8	; RsvdMaskSize
	mov byte [es:di + 0x26], 24	; RsvdFieldPosition
.lfb:
	; PhysBasePtr = 0xE0000000 (for packed/direct modes)
	cmp byte [cs:si + 9], 3
	je .ok
	mov word [es:di + 0x28], 0x0000
	mov word [es:di + 0x2A], 0xE000
.ok:
	pop si
	pop di
	pop dx
	pop cx
	mov ax, 0x004F
	jmp int10_done_no_update
.fail:
	pop si
	pop di
	pop dx
	pop cx
	mov ax, 0x014F
	jmp int10_done_no_update

; AX=4F02h: Set VBE Mode (BX = mode | bit 14 LFB | bit 15 NoClear)
int10_svga_set_mode:
	push bx
	push cx
	push dx
	push si

	; Standard VGA mode (< 0x100) via VBE 4F02h
	mov ax, bx
	and ax, 0x0FFF
	cmp ax, 0x0100
	jb .vga_fallback

	call svga_find_mode
	jc .fail

	; Remember active VBE mode in BDA bios_temp (0x40:0xAE)
	mov word [bios_temp], bx

	; If 0x102 (800x600x4bpp planar), set VGA planar Mode 0x6A regs first
	cmp word [cs:si], 0x0102
	jne .program_dispi
	push ax
	mov al, 0x6A
	test bx, 0x8000
	jz .do_6a
	or al, 0x80
.do_6a:
	xor ah, ah
	int 0x10
	pop ax

.program_dispi:
	; Disable VBE Dispi before reprogramming
	mov dx, 0x01CE
	mov ax, 4
	out dx, ax
	inc dx
	xor ax, ax
	out dx, ax

	; XRES
	dec dx
	mov ax, 1
	out dx, ax
	inc dx
	mov ax, [cs:si + 2]
	out dx, ax

	; YRES
	dec dx
	mov ax, 2
	out dx, ax
	inc dx
	mov ax, [cs:si + 4]
	out dx, ax

	; BPP
	dec dx
	mov ax, 3
	out dx, ax
	inc dx
	xor ah, ah
	mov al, [cs:si + 8]
	out dx, ax

	; BANK = 0
	dec dx
	mov ax, 5
	out dx, ax
	inc dx
	xor ax, ax
	out dx, ax

	; ENABLE (bit 0 = enable, bit 6 = LFB, bit 7 = NoClear if BX bit 15 set)
	dec dx
	mov ax, 4
	out dx, ax
	inc dx
	mov ax, 0x0041		; ENABLED | LFB_ENABLED
	test bx, 0x8000
	jz .do_enable
	or ax, 0x0080		; NOCLEARMEM
.do_enable:
	out dx, ax

	pop si
	pop dx
	pop cx
	pop bx
	mov ax, 0x004F
	jmp int10_done_no_update

.vga_fallback:
	mov word [bios_temp], bx
	test bx, 0x8000
	jz .vga_go
	or al, 0x80
.vga_go:
	xor ah, ah
	int 0x10
	pop si
	pop dx
	pop cx
	pop bx
	mov ax, 0x004F
	jmp int10_done_no_update

.fail:
	pop si
	pop dx
	pop cx
	pop bx
	mov ax, 0x014F
	jmp int10_done_no_update

; AX=4F03h: Return Current VBE Mode in BX
int10_svga_get_mode:
	mov bx, [bios_temp]
	mov ax, 0x004F
	jmp int10_done_no_update

int10_svga_select_window_func:
	push dx
	push ax
	mov ax, dx
	mov dx, 0x01CE
	push ax
	mov ax, 5		; VBE_DISPI_INDEX_BANK
	out dx, ax
	inc dx
	pop ax
	out dx, ax
	mov dx, 0x3DC
	out dx, al
	pop ax
	pop dx
	retf

int10_svga_select_window:
	push dx
	push ax
	mov ax, dx
	mov dx, 0x01CE
	push ax
	mov ax, 5
	out dx, ax
	inc dx
	pop ax
	out dx, ax
	mov dx, 0x3DC
	out dx, al
	pop ax
	pop dx
	mov ax, 0x004F
	jmp int10_done_no_update

; AX=4F04h: Save/Restore State (DL=0 query -> BX=1 64B block, DL=1/2 no-op OK)
int10_svga_state_sr:
	cmp dl, 0
	jne .sr_ok
	mov bx, 1
.sr_ok:
	mov ax, 0x004F
	jmp int10_done_no_update

; AX=4F06h: Set/Get Logical Scan Line Length
int10_svga_scanline:
	push si
	mov ax, [bios_temp]
	call svga_find_mode
	jc .sl_fail
	mov bx, [cs:si + 6]	; BytesPerScanLine
	mov cx, [cs:si + 2]	; PixelsPerScanLine
	mov dx, [cs:si + 4]	; MaxNumberOfScanLines
	pop si
	mov ax, 0x004F
	jmp int10_done_no_update
.sl_fail:
	pop si
	mov ax, 0x014F
	jmp int10_done_no_update

; AX=4F07h: Set/Get Display Start
int10_svga_disp_start:
	cmp bl, 1
	jne .ds_ok
	xor bx, bx
	xor cx, cx
	xor dx, dx
.ds_ok:
	mov ax, 0x004F
	jmp int10_done_no_update

; AX=4F08h: Set/Get DAC Palette Format (6-bit VGA DAC)
int10_svga_dac_fmt:
	mov bh, 6
	mov ax, 0x004F
	jmp int10_done_no_update

; AX=4F09h: Set/Get Palette Data (no-op success for direct-color modes)
int10_svga_palette:
	mov ax, 0x004F
	jmp int10_done_no_update
