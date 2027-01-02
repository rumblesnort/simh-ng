; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; drivers/setup.asm: Clean-room MC146818 CMOS Setup Utility & Hardware Probe
; Features:
;   - 80x25 blue-and-silver text UI invoked by <DEL> when NOFASTBOOT
;   - Live System Date & Time (RTC read/write via CMOS 0x00..0x09/0x32)
;   - Boot Order (0=HDD>CD>FD, 1=CD>HDD>FD, 2=FD>HDD>CD) honored by INT 19h
;   - Fast Boot toggle (Enabled / Disabled)
;   - Read-only live-probed Storage & PCI hardware summary
;   - Valid AT CMOS checksum recalculation (0x10..0x2D -> 0x2E..0x2F) and
;     Setup NVRAM checksum (0x3C..0x3E -> 0x3F) so OSes never warn

cpu 386

; Read CMOS register AL -> AL
setup_cmos_rd:
	out 0x70, al
	jmp $+2
	in al, 0x71
	ret

; Write AH to CMOS register AL
setup_cmos_wr:
	out 0x70, al
	jmp $+2
	mov al, ah
	out 0x71, al
	ret

; Recompute standard AT CMOS checksum: sum(0x10..0x2D) -> 0x2E(hi), 0x2F(lo)
setup_recalc_at_cksum:
	push ax
	push bx
	push cx
	xor bx, bx
	mov cl, 0x10
.sum_loop:
	mov al, cl
	call setup_cmos_rd
	xor ah, ah
	add bx, ax
	inc cl
	cmp cl, 0x2E
	jb .sum_loop
	mov al, 0x2E
	mov ah, bh
	call setup_cmos_wr
	mov al, 0x2F
	mov ah, bl
	call setup_cmos_wr
	pop cx
	pop bx
	pop ax
	ret

; Recompute Setup NVRAM checksum: (0x3C + 0x3D + 0x3E) & 0xFF -> 0x3F
setup_recalc_cksum:
	push ax
	push bx
	mov al, BOARD_CMOS_SETUP_SIG
	call setup_cmos_rd
	mov bl, al
	mov al, BOARD_CMOS_BOOT_ORDER
	call setup_cmos_rd
	add bl, al
	mov al, BOARD_CMOS_FLAGS
	call setup_cmos_rd
	add bl, al
	mov al, BOARD_CMOS_SETUP_CKSUM
	mov ah, bl
	call setup_cmos_wr
	pop bx
	pop ax
	ret

; Validate Setup NVRAM block; returns CF=0 if valid, CF=1 if corrupt/unset
setup_cmos_valid:
	push ax
	push bx
	mov al, BOARD_CMOS_SETUP_SIG
	call setup_cmos_rd
	cmp al, BOARD_CMOS_SIG_MAGIC
	jne .bad
	mov bl, al
	mov al, BOARD_CMOS_BOOT_ORDER
	call setup_cmos_rd
	cmp al, 3
	jae .bad
	add bl, al
	mov al, BOARD_CMOS_FLAGS
	call setup_cmos_rd
	add bl, al
	mov al, BOARD_CMOS_SETUP_CKSUM
	call setup_cmos_rd
	cmp al, bl
	jne .bad
	clc
	jmp .done
.bad:
	stc
.done:
	pop bx
	pop ax
	ret

; Return Boot Order in AL: 0=HDD>CD>FD, 1=CD>HDD>FD, 2=FD>HDD>CD
; Defaults to 2 (FD>HDD>CD) if Setup NVRAM is unset/invalid.
cmos_get_boot_order:
	call setup_cmos_valid
	jc .def
	mov al, BOARD_CMOS_BOOT_ORDER
	call setup_cmos_rd
	cmp al, 3
	jb .ok
.def:
	mov al, 2
.ok:
	ret

; Return ZF=0 if FASTBOOT enabled, ZF=1 if disabled (NOFASTBOOT).
; Defaults to enabled (ZF=0) if Setup NVRAM is unset/invalid.
cmos_is_fastboot:
	push ax
	call setup_cmos_valid
	jc .on
	mov al, BOARD_CMOS_FLAGS
	call setup_cmos_rd
	test al, 0x01
	jmp .done
.on:
	or al, 1			; ZF=0
.done:
	pop ax
	ret

; Save Setup fields: BL = boot_order (0..2), BH = flags (bit0 = FASTBOOT)
setup_save_cmos:
	push ax
	mov al, BOARD_CMOS_SETUP_SIG
	mov ah, BOARD_CMOS_SIG_MAGIC
	call setup_cmos_wr
	mov al, BOARD_CMOS_BOOT_ORDER
	mov ah, bl
	call setup_cmos_wr
	mov al, BOARD_CMOS_FLAGS
	mov ah, bh
	call setup_cmos_wr
	call setup_recalc_cksum
	call setup_recalc_at_cksum
	pop ax
	ret

; Read extended memory in MB -> AX (live from CMOS 0x17..0x18 & 0x34..0x35)
setup_get_ram_mb:
	push bx
	push cx
	push dx
	mov al, 0x18
	call setup_cmos_rd
	mov ah, al
	mov al, 0x17
	call setup_cmos_rd
	; AX = ext_kb below 64 MB (0..65535)
	mov cl, 10
	shr ax, cl			; MB above 1 MB
	inc ax				; +1 MB base
	mov bx, ax
	; Add above-16MB CMOS 0x34..0x35 (64 KB blocks) if > 64 MB
	mov al, 0x35
	call setup_cmos_rd
	mov ah, al
	mov al, 0x34
	call setup_cmos_rd
	test ax, ax
	jz .done
	mov cl, 4
	shr ax, cl			; 64 KB blocks -> MB
	add ax, 16
	cmp ax, bx
	jbe .done
	mov bx, ax
.done:
	mov ax, bx
	pop dx
	pop cx
	pop bx
	ret

; Query ATA/ATAPI IDENTIFY words 27..46 (40-byte model string) for Primary channel
; In: AL = 0xA0 (Master) or 0xB0 (Slave), ES:DI = 41-byte output buffer
; Out: CF=0 if present (null-terminated trimmed string), CF=1 if absent
ide_probe_model:
	push ax
	push bx
	push cx
	push dx
	push di

	mov bl, al			; save drive select (0xA0 / 0xB0)
	mov dx, IDE_PORT_HEAD_DRV_LBA
	out dx, al

	mov dx, IDE_PORT_STATUS
	in al, dx
	cmp al, 0xFF
	je .absent
	test al, al
	jz .absent

	; Try IDENTIFY DEVICE (0xEC) first; if ERR, try IDENTIFY PACKET (0xA1)
	mov dx, IDE_PORT_CMD
	mov al, 0xEC
	out dx, al
	call atapi_wait_drq
	jnc .got_data

	mov dx, IDE_PORT_HEAD_DRV_LBA
	mov al, bl
	out dx, al
	mov dx, IDE_PORT_CMD
	mov al, 0xA1
	out dx, al
	call atapi_wait_drq
	jc .absent

.got_data:
	xor bx, bx			; word index 0..255
	mov cx, 256
	mov dx, IDE_PORT_DATA
.rd_word:
	in ax, dx
	cmp bx, 27
	jb .skip_w
	cmp bx, 46
	ja .skip_w
	; ATA strings are byte-swapped in each 16-bit word
	xchg al, ah
	mov [es:di], ax
	add di, 2
.skip_w:
	inc bx
	loop .rd_word

	mov byte [es:di], 0
	; Trim trailing spaces
	mov cx, 40
.trim:
	dec di
	cmp byte [es:di], ' '
	jne .trim_done
	mov byte [es:di], 0
	loop .trim
.trim_done:
	pop di
	push di
	cmp byte [es:di], 0
	je .absent
	clc
	jmp .ret
.absent:
	stc
.ret:
	pop di
	pop dx
	pop cx
	pop bx
	pop ax
	ret

; Print live hardware summary during POST (RAM, IDE0/IDE1, PCI device count)
print_hw_summary:
	push ax
	push bx
	push cx
	push dx
	push si
	push di
	push es

	; Extended RAM size
	mov si, msg_post_mem
	call putsv
	call setup_get_ram_mb
	call print_u16v
	mov si, msg_post_mb
	call putsv

	; Scratch buffer at 0x07E0:0000 for ATA model strings (safe before boot)
	mov ax, 0x07E0
	mov es, ax

	; Primary Master (IDE0)
	mov si, msg_post_ide0
	call putsv
	xor di, di
	mov al, 0xA0
	call ide_probe_model
	jc .no_ide0
	call setup_put_es_di
	jmp .ide0_done
.no_ide0:
	mov si, msg_post_none
	call putsv
.ide0_done:
	mov si, msg_crlf
	call putsv

	; Primary Slave (IDE1)
	mov si, msg_post_ide1
	call putsv
	xor di, di
	mov al, 0xB0
	call ide_probe_model
	jc .no_ide1
	call setup_put_es_di
	jmp .ide1_done
.no_ide1:
	mov si, msg_post_none
	call putsv
.ide1_done:
	mov si, msg_crlf
	call putsv

	; Live PCI bus 0 device scan count
	call setup_count_pci_devs
	mov si, msg_post_pci
	call putsv
	call print_u16v
	mov si, msg_post_pci_end
	call putsv

	pop es
	pop di
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	ret

; Print null-terminated ES:DI string via TTY
setup_put_es_di:
	push ax
	push di
.loop:
	mov al, [es:di]
	inc di
	test al, al
	jz .done
	call putchv
	jmp .loop
.done:
	pop di
	pop ax
	ret

; Count present PCI devices on bus 0 (slot 0..31, fn 0) -> AX
setup_count_pci_devs:
	push bx
	push dx
	xor bx, bx			; count
	xor cx, cx			; dev 0..31
.lp:
	cmp cx, 32
	jae .done
	xor eax, eax
	mov ax, cx
	shl eax, 11			; dev << 11
	or eax, 0x80000000
	mov dx, 0x0CF8
	out dx, eax
	mov dx, 0x0CFC
	in eax, dx
	cmp eax, 0xFFFFFFFF
	je .next
	inc bx
.next:
	inc cx
	jmp .lp
.done:
	mov ax, bx
	pop dx
	pop bx
	ret

; Direct 0xB800 text-mode draw helpers
; Put CS:SI null-terminated string at row DH, col DL, attr AH
setup_draw_str:
	push ax
	push bx
	push dx
	push si
	push di
	push es
	mov bx, 0xB800
	mov es, bx
	xor bx, bx
	mov bl, dh
	mov di, bx
	shl di, 6			; row * 64
	shl bx, 4			; row * 16
	add di, bx			; row * 80
	xor bx, bx
	mov bl, dl
	add di, bx
	shl di, 1			; *2 bytes per cell
.lp:
	mov al, [cs:si]
	inc si
	test al, al
	jz .done
	mov [es:di], ax
	add di, 2
	jmp .lp
.done:
	pop es
	pop di
	pop si
	pop dx
	pop bx
	pop ax
	ret

; Put single BCD byte AL as 2 ASCII digits at ES:DI with attr AH
setup_draw_bcd:
	push ax
	push bx
	mov bl, al
	shr al, 4
	add al, '0'
	mov [es:di], ax
	add di, 2
	mov al, bl
	and al, 0x0F
	add al, '0'
	mov [es:di], ax
	add di, 2
	pop bx
	pop ax
	ret

; Clear entire 80x25 screen with attr AH
setup_clear_screen:
	push ax
	push cx
	push di
	push es
	mov cx, 0xB800
	mov es, cx
	xor di, di
	mov al, ' '
	mov cx, 80 * 25
	cld
	rep stosw
	pop es
	pop di
	pop cx
	pop ax
	ret

; Helper: BCD increment with wrap (AL=cur bcd, CL=max inclusive, CH=min) -> AL
setup_bcd_inc:
	push bx
	mov bl, al
	shr al, 4
	mov bh, 10
	mul bh
	and bl, 0x0F
	add al, bl			; binary
	inc al
	cmp al, cl
	jbe .ok
	mov al, ch
.ok:
	xor ah, ah
	div bh				; AL=tens, AH=ones
	shl al, 4
	or al, ah
	pop bx
	ret

; Interactive <DEL> CMOS Setup Utility (80x25 blue & silver)
bios_setup_entry:
	push ax
	push bx
	push cx
	push dx
	push si
	push di
	push bp
	push ds
	push es

	; Ensure clean text mode 3
	mov ax, 0x0003
	int 0x10

	; Load current CMOS settings into BL (boot_order) and BH (flags)
	call cmos_get_boot_order
	mov bl, al
	mov bh, 1
	call cmos_is_fastboot
	jnz .fb_loaded
	xor bh, bh
.fb_loaded:
	xor bp, bp			; BP = selected row (0..6)

.redraw:
	push bx
	mov ah, 0x1F			; Blue background, bright white text
	call setup_clear_screen

	; Top bar (silver background)
	mov ax, 0xB800
	mov es, ax
	xor di, di
	mov ax, 0x7020
	mov cx, 80
	rep stosw
	mov dh, 0
	mov dl, 20
	mov ah, 0x70
	mov si, msg_su_title
	call setup_draw_str

	; Subtitle
	mov dh, 2
	mov dl, 4
	mov ah, 0x1E
	mov si, msg_su_sub
	call setup_draw_str

	pop bx
	push bx

	; Draw menu rows (rows 4..10)
	xor cx, cx			; row index 0..6
.row_loop:
	mov dh, cl
	add dh, 4
	mov dl, 6
	mov ah, 0x1F
	cmp cx, bp
	jne .no_hl
	mov ah, 0x70			; Selected highlight
.no_hl:
	cmp cx, 0
	je .r0
	cmp cx, 1
	je .r1
	cmp cx, 2
	je .r2
	cmp cx, 3
	je .r3
	cmp cx, 4
	je .r4
	cmp cx, 5
	je .r5
	mov si, msg_su_exit
	jmp .r_draw
.r0:	mov si, msg_su_time
	jmp .r_draw
.r1:	mov si, msg_su_date
	jmp .r_draw
.r2:	mov si, msg_su_boot
	jmp .r_draw
.r3:	mov si, msg_su_fast
	jmp .r_draw
.r4:	mov si, msg_su_def
	jmp .r_draw
.r5:	mov si, msg_su_save
.r_draw:
	call setup_draw_str
	inc cx
	cmp cx, 7
	jb .row_loop

	pop bx
	push bx

	; Draw live RTC Time value (row 4, col 34)
	mov ax, 0xB800
	mov es, ax
	mov di, (4 * 80 + 34) * 2
	mov ah, 0x1E
	mov al, 0x04
	call setup_cmos_rd
	call setup_draw_bcd
	mov al, ':'
	mov [es:di], ax
	add di, 2
	mov al, 0x02
	call setup_cmos_rd
	call setup_draw_bcd
	mov al, ':'
	mov [es:di], ax
	add di, 2
	mov al, 0x00
	call setup_cmos_rd
	call setup_draw_bcd

	; Draw live RTC Date value (row 5, col 34)
	mov di, (5 * 80 + 34) * 2
	mov ah, 0x1E
	mov al, 0x32
	call setup_cmos_rd
	call setup_draw_bcd
	mov al, 0x09
	call setup_cmos_rd
	call setup_draw_bcd
	mov al, '-'
	mov [es:di], ax
	add di, 2
	mov al, 0x08
	call setup_cmos_rd
	call setup_draw_bcd
	mov al, '-'
	mov [es:di], ax
	add di, 2
	mov al, 0x07
	call setup_cmos_rd
	call setup_draw_bcd

	; Draw Boot Order value (row 6, col 34)
	mov dh, 6
	mov dl, 34
	mov ah, 0x1E
	cmp bl, 0
	je .bo0
	cmp bl, 1
	je .bo1
	mov si, msg_su_bo2
	jmp .bo_draw
.bo0:	mov si, msg_su_bo0
	jmp .bo_draw
.bo1:	mov si, msg_su_bo1
.bo_draw:
	call setup_draw_str

	; Draw Fast Boot value (row 7, col 34)
	mov dh, 7
	mov dl, 34
	mov ah, 0x1E
	test bh, 0x01
	jz .fb_off
	mov si, msg_su_en
	jmp .fb_draw
.fb_off:
	mov si, msg_su_dis
.fb_draw:
	call setup_draw_str

	; Hardware info footer box (rows 13..16)
	mov dh, 13
	mov dl, 4
	mov ah, 0x1B
	mov si, msg_su_hw
	call setup_draw_str

	; Keys hint bar (row 23)
	mov dh, 23
	mov dl, 4
	mov ah, 0x70
	mov si, msg_su_keys
	call setup_draw_str

	pop bx

	; Wait for key via INT 16h AH=00h
	xor ah, ah
	int 0x16

	cmp ah, 0x48			; Up
	je .k_up
	cmp ah, 0x50			; Down
	je .k_down
	cmp ah, 0x4B			; Left
	je .k_change
	cmp ah, 0x4D			; Right
	je .k_change
	cmp al, 0x0D			; Enter
	je .k_enter
	cmp ah, 0x44			; F10 = Save & Exit
	je .k_save
	cmp al, 0x1B			; Esc = Exit Without Saving
	je .k_exit
	jmp .redraw

.k_up:
	test bp, bp
	jz .redraw
	dec bp
	jmp .redraw
.k_down:
	cmp bp, 6
	jae .redraw
	inc bp
	jmp .redraw
.k_change:
	cmp bp, 0
	je .chg_hour
	cmp bp, 1
	je .chg_day
	cmp bp, 2
	je .chg_boot
	cmp bp, 3
	je .chg_fast
	jmp .redraw
.chg_hour:
	mov al, 0x04
	call setup_cmos_rd
	mov cl, 23
	mov ch, 0
	call setup_bcd_inc
	mov ah, al
	mov al, 0x04
	call setup_cmos_wr
	jmp .redraw
.chg_day:
	mov al, 0x07
	call setup_cmos_rd
	mov cl, 28
	mov ch, 1
	call setup_bcd_inc
	mov ah, al
	mov al, 0x07
	call setup_cmos_wr
	jmp .redraw
.chg_boot:
	inc bl
	cmp bl, 3
	jb .redraw
	xor bl, bl
	jmp .redraw
.chg_fast:
	xor bh, 0x01
	jmp .redraw
.k_enter:
	cmp bp, 4
	je .load_def
	cmp bp, 5
	je .k_save
	cmp bp, 6
	je .k_exit
	jmp .k_change
.load_def:
	mov bl, 2			; Default: FD -> HDD -> CD
	mov bh, 1			; Default: FASTBOOT Enabled
	jmp .redraw
.k_save:
	call setup_save_cmos
.k_exit:
	mov ax, 0x0003
	int 0x10

	pop es
	pop ds
	pop bp
	pop di
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	ret

msg_post_mem:     db "Memory: ", 0
msg_post_mb:      db " MB Extended RAM OK", 13, 10, 0
msg_post_ide0:    db "Primary Master : ", 0
msg_post_ide1:    db "Primary Slave  : ", 0
msg_post_none:    db "None", 0
msg_post_pci:     db "PCI Bus 0      : ", 0
msg_post_pci_end: db " device(s) detected", 13, 10, 0
msg_press_del:    db 13, 10, "Press <DEL> to enter SETUP...", 13, 10, 0

msg_su_title:     db "simh-ng x86 BIOS Setup Utility", 0
msg_su_sub:       db "Board: "
                  db BOARD_ID_NAME, 0
msg_su_time:      db "System Time (HH:MM:SS)", 0
msg_su_date:      db "System Date (YYYY-MM-DD)", 0
msg_su_boot:      db "Boot Order", 0
msg_su_fast:      db "Fast Boot", 0
msg_su_def:       db "Load Optimal Defaults", 0
msg_su_save:      db "Save & Exit (F10)", 0
msg_su_exit:      db "Exit Without Saving (Esc)", 0
msg_su_bo0:       db "HDD -> CD-ROM -> Floppy", 0
msg_su_bo1:       db "CD-ROM -> HDD -> Floppy", 0
msg_su_bo2:       db "Floppy -> HDD -> CD-ROM", 0
msg_su_en:        db "Enabled ", 0
msg_su_dis:       db "Disabled", 0
msg_su_hw:        db "Live storage & PCI hardware summary shown on POST screen.", 0
msg_su_keys:      db "Up/Down:Select  Left/Right/Enter:Change  F10:Save&Exit  Esc:Exit", 0

cpu 8086
