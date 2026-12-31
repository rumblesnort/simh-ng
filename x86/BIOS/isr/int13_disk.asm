; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
; Disk BIOS ([IBM-PCAT], [EDD], [ELTORITO])
;

%if (USE_IDE_HDD == 1)
%include "drivers/ide.asm"
%include "drivers/fdc.asm"
%endif

int13:
	; Set interrupt flag to make MS-DOS work
	push bp
	mov bp, sp
	or word [bp+6], 0x0200
	pop bp

	cld

	cmp ah, 0
	je int13_reset
	cmp ah, 1
	je int13_get_last_error
	cmp ah, 2
	je int13_read
	cmp ah, 3
	je int13_write

	cmp ah, 4
	je int13_verify
	cmp ah, 8
	je int13_get_params
	cmp ah, 0x10
	je int13_10
	cmp ah, 0x15
	je int13_get_type
	cmp ah, 0x41
	je int13_edd_check
	cmp ah, 0x42
	je int13_edd_read
	cmp ah, 0x43
	je int13_edd_write
	cmp ah, 0x48
	je int13_edd_params
	cmp ah, 0x4B
	je int13_eltorito_status
	jmp int13_no_command

int13_success:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [disk_error], 0
	pop ds
	pop ax
	mov ah, 0
	clc
	jmp iret_carry

int13_not_ready:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [disk_error], 0xAA
	pop ds
	pop ax
	mov ah, 0xAA
	stc
	jmp iret_carry

int13_no_command:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [disk_error], 1
	pop ds
	pop ax
	mov ah, 0x01
	stc
	jmp iret_carry

int13_no_drive:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [disk_error], 15
	pop ds
	pop ax
	mov ah, 15
	stc
	jmp iret_carry

int13_write_protect:
	; [IBM-PCAT] / [RBIL] INT 13h status 03h = write-protected media
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [disk_error], 0x03
	pop ds
	pop ax
	mov ah, 0x03
	stc
	jmp iret_carry

int13_reset:
	; Reset the drive
	cmp dl, 0x00
	je int13_success
	cmp dl, 0x80
	je int13_success
	cmp dl, 0xE0
	je int13_success
	jmp int13_not_ready

int13_get_last_error:
	; Get last error
	push bx
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov bl, [disk_error]
	pop ds
	pop ax
	mov ah, bl
	pop bx
	iret

; int13_02
; Disk read
; In:
;   AL - number of sectors to read
;   CH - cylinder
;   CL - sector
;   DH - head
;   DL - drive number
;   ES:BX - buffer
int13_read:
	cmp al, 0
	jne int13_read_check_al_done
	mov al, 1
int13_read_check_al_done:

%if (USE_IDE_HDD == 1)
	cmp dl, 0x00
	je .read_fd0
	cmp dl, 0x80
	jne int13_not_ready
	push ax
	push bx
	push cx
	push dx
	call ide_read
	pop dx
	pop cx
	pop bx
	pop ax
	jc int13_not_ready
	jmp int13_success
.read_fd0:
	; [ELTORITO] Redirect DL=0x00 reads to ATAPI when floppy emulation is active
	push ax
	push ds
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	cmp byte [0], 1
	pop ds
	pop ax
	je .read_eltorito_fd0
	push ax
	push bx
	push cx
	push dx
	call fdc_read
	pop dx
	pop cx
	pop bx
	pop ax
	jc int13_not_ready
	jmp int13_success
.read_eltorito_fd0:
	push ax
	push bx
	push cx
	push dx
	push si
	push di
	push bp
	push es
	mov bp, ax
	and bp, 0x00FF			; BP = remaining sector count
.et_rd_loop:
	or bp, bp
	jz .et_rd_ok
	; Compute 512-byte offset LBA512 = (C * 2 + H) * spt + (S - 1)
	push bx
	push es
	push cx
	push dx
	mov al, ch			; C low 8 bits
	xor ah, ah
	shl ax, 1			; C * 2 (heads = 2)
	mov dl, dh			; H (0..1)
	xor dh, dh
	add ax, dx			; C * 2 + H
	push ds
	mov dx, ELTORITO_STATE_SEG
	mov ds, dx
	mov dl, [2]			; spt (15 / 18 / 36)
	xor dh, dh
	mul dx				; AX = (C*2+H)*spt (<= 2880*2 < 65535)
	mov dl, cl
	and dl, 0x3F
	dec dl				; S - 1
	xor dh, dh
	add ax, dx			; AX = LBA512 (0..5759)
	mov si, ax
	and si, 3			; slice index (0..3) inside 2048-byte CD sector
	shr ax, 1
	shr ax, 1			; CD sector offset = LBA512 >> 2
	add ax, [6]			; base_lba_lo
	mov dx, [8]			; base_lba_hi
	adc dx, 0
	pop ds
	push si
	mov bx, ELTORITO_BUF_SEG
	mov es, bx
	xor bx, bx
	call atapi_read_sector
	pop si
	jc .et_rd_pop_fail
	; Copy 512-byte slice [ELTORITO_BUF_SEG : si*512] -> caller [saved ES : saved BX]
	pop dx
	pop cx
	pop es
	pop bx
	push ds
	push si
	push di
	push cx
	mov ax, si
	xchg ah, al			; slice * 256 (8086-safe)
	shl ax, 1			; offset = slice * 512 (0, 512, 1024, 1536)
	mov si, ax
	mov ax, ELTORITO_BUF_SEG
	mov ds, ax
	mov di, bx
	mov cx, 256
	cld
	rep movsw
	pop cx
	pop di
	pop si
	pop ds
	; Advance ES:BX by 512 bytes (bump BX by 512; carry via ES if needed)
	add bx, 512
	jnc .et_no_wrap
	mov ax, es
	add ax, 0x1000
	mov es, ax
.et_no_wrap:
	; Advance CHS (C, H, S) for next sector
	push ds
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	mov al, [2]			; spt
	pop ds
	mov ah, cl
	and ah, 0x3F
	inc ah				; next sector
	cmp ah, al
	jbe .et_same_head
	mov ah, 1
	xor dh, 1			; flip head 0<->1
	jnz .et_same_head
	inc ch				; next cylinder
.et_same_head:
	and cl, 0xC0
	or cl, ah
	dec bp
	jmp .et_rd_loop
.et_rd_pop_fail:
	pop dx
	pop cx
	pop es
	pop bx
	pop es
	pop bp
	pop di
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	jmp int13_not_ready
.et_rd_ok:
	pop es
	pop bp
	pop di
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	jmp int13_success
%endif
	jmp int13_not_ready


; int13_03
; Disk write
; In:
;   AL - number of sectors to write
;   CH - cylinder
;   CL - sector
;   DH - head
;   DL - drive number
;   ES:BX - buffer
int13_write:
%if (DISKS_READONLY)
	jmp int13_success
%endif

	cmp al, 0
	jne int13_write_check_al_done
	mov al, 1
int13_write_check_al_done:

%if (USE_IDE_HDD == 1)
	cmp dl, 0x00
	je .write_fd0
	cmp dl, 0x80
	jne int13_not_ready
	push ax
	push bx
	push cx
	push dx
	call ide_write
	pop dx
	pop cx
	pop bx
	pop ax
	jc int13_not_ready
	jmp int13_success
.write_fd0:
	; [ELTORITO] Emulated CD floppy is read-only; never write through to real FDC.
	push ax
	push ds
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	cmp byte [0], 1
	pop ds
	pop ax
	je int13_write_protect
	push ax
	push bx
	push cx
	push dx
	call fdc_write
	pop dx
	pop cx
	pop bx
	pop ax
	jc int13_not_ready
	jmp int13_success
%endif	; USE_IDE_HDD
	jmp int13_not_ready

; int13_04
; Verify sectors
; In:
;   DL - drive number
int13_verify:
	cmp dl, 0x80
	jne int13_not_ready
	jmp int13_success

; int13_08
; Get drive parameters
; In:
;   DL - drive number
int13_get_params:
	cmp dl, 0
	je int13_08_floppy
	cmp dl, 0x80
	jne int13_no_drive
	mov bl, 41
	mov dl, 1
	mov dh, 15
	mov ch, 255	; cyl
	mov cl, 255	; sect
	jmp int13_success

int13_08_floppy:
	mov ax, cs
	mov es, ax
	mov di, dbt_floppy
	xor ax, ax
	mov bx, 4
	mov dl, 1
	mov dh, 1
	mov ch, 79
	mov cl, 18
	push ds
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	cmp byte [0], 1
	jne .et_08_done
	mov cl, [2]			; emulated spt (15 / 18 / 36)
	mov al, [1]			; media type
	cmp al, 1
	jne .et_08_chk3
	mov bl, 2			; 1.2 MB 5.25"
	jmp .et_08_done
.et_08_chk3:
	cmp al, 3
	jne .et_08_done
	mov bl, 6			; 2.88 MB 3.5"
.et_08_done:
	pop ds
	xor ax, ax
	jmp int13_success

dbt_hdd:
	db 1, 1, 1, 2, 63, 1, 2, 1, 0xff, 1, 1

dbt_floppy:
	db 1, 1, 1, 2, 18, 1, 2, 1, 0xff, 1, 1

; int13_10
; Check if device is ready
; In:
;   DL - drive number
int13_10:
	cmp dl, 0x80
	jne int13_not_ready
	jmp int13_success

; int13_get_type
; Get drive type
; In:
;   DL - drive number
int13_get_type:
	cmp dl, 0
	je int13_15_floppy
	cmp dl, 0x80
	jne int13_no_drive
	mov ah, 3
	mov cx, 0x000F ; 504 MB
	mov dx, 0xC000
	clc
	jmp iret_carry

int13_15_floppy:
	mov ah, 1
	clc
	jmp iret_carry

; int13_calc_lba
; Convert CHS to LBA
; In:
;   AL - number of sectors to read
;   CH - cylinder
;   CL - sector
;   DH - head
;   DL - drive number
int13_calc_lba:
	; lba = (cyl * num_heads + head) * num_sects + sect - 1
	; lba = (CH * 16 + DH) * 63 + CL
	; temp = cx;
	; CX = CH;
	; CX <<= 4;
	; DX = DH;
	; CX += DX;
	; AX = CX * 63;
	; CX = temp;
	; CH = 0;
	; AX += CX;

	push cx		; temp = CX;
	xchg cl, ch	; CX = CH;

	shr ch, 1
	shr ch, 1
	shr ch, 1
	shr ch, 1
	shr ch, 1
	shr ch, 1

	and cx, 0x3FF
	shl cx, 1	; CX <<= 4;
	shl cx, 1
	shl cx, 1
	shl cx, 1
	mov dl, dh      ; DX = DH;
	xor dh, dh
	add cx, dx      ; CX += DX;
	mov ax, 63	
	mul cx          ; DX:AX = CX * 63;
	pop cx
	and cx, 0x3F
	dec cx
	add ax, cx	; AX += CL;
	adc dx, 0       ; DX:AX = lba32

	ret

; int13_edd_check (AH=41h): EDD Installation Check [EDD]
int13_edd_check:
	cmp bx, 0x55AA
	jne int13_no_command
	cmp dl, 0x80
	je .hdd
	cmp dl, 0xE0
	jne int13_no_command
.ok:
	mov ah, 0x21			; EDD 1.1
	mov bx, 0xAA55
	mov cx, 0x0005			; fixed disk / EDD + removable/CD
	clc
	jmp iret_carry
.hdd:
	mov ah, 0x21			; EDD 1.1
	mov bx, 0xAA55
	mov cx, 0x0001			; fixed disk packet access (AH=42h/48h)
	clc
	jmp iret_carry

; int13_edd_read (AH=42h): Extended Read Sectors (DS:SI = DAP) [EDD]
int13_edd_read:
	cmp dl, 0x80
	je .hdd
	cmp dl, 0xE0
	jne int13_no_command
	push bx
	push cx
	push dx
	push es
	push ax

	mov cx, [si + 2]		; sector count
	or cx, cx
	jz .done_ok
	mov bx, [si + 4]		; buffer offset
	mov ax, [si + 6]		; buffer segment
	mov es, ax
	mov ax, [si + 8]		; LBA[15:0]
	mov dx, [si + 10]		; LBA[31:16]
.loop:
	call atapi_read_sector
	jc .fail
	add ax, 1
	adc dx, 0
	push ax
	mov ax, es
	add ax, 0x0080			; advance 2048 bytes via ES
	mov es, ax
	pop ax
	loop .loop
.done_ok:
	pop ax
	pop es
	pop dx
	pop cx
	pop bx
	jmp int13_success
.fail:
	pop ax
	pop es
	pop dx
	pop cx
	pop bx
	jmp int13_not_ready

.hdd:
	push bx
	push cx
	push dx
	push es
	push ax

	mov cx, [si + 2]		; sector count
	or cx, cx
	jz .hdd_ok
	mov bx, [si + 4]		; buffer offset
	mov ax, [si + 6]		; buffer segment
	mov es, ax
	mov ax, [si + 8]		; LBA[15:0]
	mov dx, [si + 10]		; LBA[31:16]
.hdd_loop:
	call ide_read_lba28
	jc .hdd_fail
	add ax, 1
	adc dx, 0
	push ax
	mov ax, es
	add ax, 0x0020			; advance 512 bytes via ES
	mov es, ax
	pop ax
	loop .hdd_loop
.hdd_ok:
	pop ax
	pop es
	pop dx
	pop cx
	pop bx
	jmp int13_success
.hdd_fail:
	pop ax
	pop es
	pop dx
	pop cx
	pop bx
	jmp int13_not_ready

; int13_edd_write (AH=43h): Extended Write Sectors (DS:SI = Disk Address Packet) [EDD]
int13_edd_write:
	cmp dl, 0x80
	jne int13_no_drive
	push bx
	push cx
	push dx
	push es
	push ax

	mov cx, [si + 2]		; sector count
	or cx, cx
	jz .ok
	mov bx, [si + 4]		; buffer offset
	mov ax, [si + 6]		; buffer segment
	mov es, ax
	mov ax, [si + 8]		; LBA[15:0]
	mov dx, [si + 10]		; LBA[31:16]
.loop:
	call ide_write_lba28
	jc .fail
	add ax, 1
	adc dx, 0
	push ax
	mov ax, es
	add ax, 0x0020			; advance 512 bytes via ES
	mov es, ax
	pop ax
	loop .loop
.ok:
	pop ax
	pop es
	pop dx
	pop cx
	pop bx
	jmp int13_success
.fail:
	pop ax
	pop es
	pop dx
	pop cx
	pop bx
	jmp int13_not_ready

; int13_edd_params (AH=48h): Get Drive Parameters (DS:SI = result buffer) [EDD]
int13_edd_params:
	cmp dl, 0x80
	je .hdd
	cmp dl, 0xE0
	jne int13_no_drive
	push cx
	push bx
	mov bx, si
	xor cx, cx
	mov word [bx + 0], 0x001E	; buffer size = 30
	mov word [bx + 2], 0x0004	; flags: removable
	mov word [bx + 4], cx		; cyl
	mov word [bx + 6], cx
	mov word [bx + 8], cx		; heads
	mov word [bx + 10], cx
	mov word [bx + 12], cx		; spt
	mov word [bx + 14], cx
	mov word [bx + 16], cx		; total sectors
	mov word [bx + 18], 0x0005
	mov word [bx + 20], cx
	mov word [bx + 22], cx
	mov word [bx + 24], 2048	; bytes per sector
	mov word [bx + 26], cx
	mov word [bx + 28], cx
	pop bx
	pop cx
	jmp int13_success
.hdd:
	push ax
	push bx
	push cx
	push dx
	call ide_identify_lba_sectors
	mov bx, si
	xor cx, cx
	mov word [bx + 0], 0x001A	; EDD 1.x buffer size = 26
	mov word [bx + 2], 0x0002	; flags: CHS geometry valid
	mov word [bx + 4], HDD_CYLINDERS
	mov word [bx + 6], cx
	mov word [bx + 8], HDD_HEADS
	mov word [bx + 10], cx
	mov word [bx + 12], HDD_SECTORS
	mov word [bx + 14], cx
	mov word [bx + 16], ax		; total LBA28 sectors [15:0]
	mov word [bx + 18], dx		; total LBA28 sectors [31:16]
	mov word [bx + 20], cx		; [47:32]
	mov word [bx + 22], cx		; [63:48]
	mov word [bx + 24], 512		; bytes per sector
	pop dx
	pop cx
	pop bx
	pop ax
	jmp int13_success

; int13_eltorito_status (AH=4Bh, AL=00h/01h): Terminate / Get Status [ELTORITO]
int13_eltorito_status:
	cmp al, 0x00
	je .terminate
	cmp al, 0x01
	jne int13_no_command
	cmp dl, 0xE0
	je .ok
	cmp dl, 0x00
	je .ok
	cmp dl, 0x7F			; [ELTORITO] §5.3: 7Fh queries booted CD
	jne int13_no_drive
.ok:
	push cx
	push bx
	push ds
	mov bx, si
	mov cx, 19
.clr:
	mov byte [bx], 0
	inc bx
	loop .clr
	mov bx, si
	mov byte [bx + 0], 0x13		; packet size = 19
	mov byte [bx + 1], 0x00		; no emulation
	mov byte [bx + 2], 0xE0		; drive number
	mov byte [bx + 8], 0x01		; ATAPI device 1 (Primary Slave)
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	cmp byte [0], 1
	jne .not_emul
	mov al, [1]			; media type (1/2/3)
	mov cl, [2]			; spt
	pop ds
	mov [bx + 1], al		; emulated floppy media type
	mov byte [bx + 2], 0x00		; emulated drive DL=0x00
	mov byte [bx + 15], cl		; max sector count
	mov byte [bx + 16], 0x01	; max head (0..1)
	mov byte [bx + 14], 79		; max cyl (0..79)
	pop bx
	pop cx
	jmp int13_success
.not_emul:
	pop ds
	pop bx
	pop cx
	jmp int13_success
.terminate:
	push ds
	push ax
	mov ax, ELTORITO_STATE_SEG
	mov ds, ax
	mov byte [0], 0
	pop ax
	pop ds
	jmp int13_success
