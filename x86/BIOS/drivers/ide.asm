; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
; Compact IDE HDD driver (poll-mode)
;

%define IDE_HDD_READ		0x20
%define IDE_HDD_WRITE		0x30

%define IDE_STATUS_DRQ		0x08

%define IDE_PORT_DATA		0x1F0
%define IDE_PORT_COUNT		0x1F2
%define IDE_PORT_SECTOR		0x1F3
%define IDE_PORT_CYL_LOW	0x1F4
%define IDE_PORT_CYL_HIGH	0x1F5
%define IDE_PORT_HEAD_DRV_LBA	0x1F6
%define IDE_PORT_CMD		0x1F7
%define IDE_PORT_STATUS		0x1F7
%define IDE_PORT_ALT_STATUS	0x3F6

; ide_send_chs
; Sends number of sectors, drive number and CHS to IDE HDD
; In:
;   AL - number of sectors
;   CH - cylinder
;   CL - sector
;   DH - head
;   DL - drive number
ide_send_chs:
	push ax
	push cx
	push dx

	push dx

	; 0x1F2 - number of sectors
	mov dx, IDE_PORT_COUNT
	out dx, al

	; 0x1F3 - sector
	mov al, cl
	and al, 0x3F
	mov dx, IDE_PORT_SECTOR
	out dx, al

	; 0x1F4 - cylinder low
	mov al, ch
	mov dx, IDE_PORT_CYL_LOW
	out dx, al

	; 0x1F5 - cylinder high
	mov al, cl
	mov cl, 6
	shr al, cl
	mov dx, IDE_PORT_CYL_HIGH
	out dx, al

	pop dx
	
	; 0x1F6 - drive (0x10) / lba (0x40) / head (0x0F)
	shl dl, 1
	shl dl, 1
	shl dl, 1
	shl dl, 1
	or dl, dh
	and dl, 0x1F
	; [ATA2] Device/Head register: bits 7 and 5 are obsolete-but-set (1x1xxxxx).
	; Win95 ESDI_506.PDR traps the BIOS port writes during its INT 13h probe and
	; compares this byte with its own encoding; 0x0F instead of 0xAF logged
	; "ESDI head mismatch" and forced real-mode compatibility mode.
	or dl, 0xA0
	mov al, dl
	mov dx, IDE_PORT_HEAD_DRV_LBA
	out dx, al

	pop dx
	pop cx
	pop ax	
	ret


; ide_wait
; Waits until the device has PIO data to transfer, or is ready to accept PIO data
; In:
;   none
; Out:
;   CF = 0 - ok
; ide_clear_irq_flag - clear BDA 0040:008Eh before issuing an ATA command.
ide_clear_irq_flag:
	push ax
	push ds
	mov ax, 0x40
	mov ds, ax
	mov byte [0x8E], 0
	pop ds
	pop ax
	ret

; ide_wait_irq - [IBM-PCAT] interrupt-driven completion: enable interrupts and
; wait for INT 76h to set 0040:008Eh, then clear it and read STATUS to drop
; INTRQ.  Win95 ESDI_506.PDR virtualizes IRQ 14 and traps this BIOS during its
; INT 13h probe; a BIOS that returns before the IRQ is serviced leaves the IRQ
; physically masked (no virtual EOI yet), so the driver's own probe read never
; sees INTRQ ("ESDI access to drive failed (IRQ?), so punting").  Falls back
; to plain status polling after a bounded wait if IRQ 14 is masked.
ide_wait_irq:
	push ax
	push cx
	push dx
	push ds
	mov ax, 0x40
	mov ds, ax
	sti
	mov cx, 0x4000
.wait:
	cmp byte [0x8E], 0
	jne .got
	loop .wait
	jmp .done
.got:
	mov byte [0x8E], 0
	mov dx, IDE_PORT_STATUS
	in al, dx
.done:
	pop ds
	pop dx
	pop cx
	pop ax
	ret

ide_wait:
	push ax
	push cx
	push dx
	mov cx, 65535
	mov dx, IDE_PORT_STATUS
ide_wait_loop:
	in al, dx
	test al, IDE_STATUS_DRQ
	jnz ide_wait_ok
	loop ide_wait_loop
	stc
	jmp ide_wait_done
ide_wait_ok:
	clc
ide_wait_done:
	pop dx
	pop cx
	pop ax
	ret


; ide_read
; IDE HDD read
; In:
;   AL - number of sectors to read
;   CH - cylinder
;   CL - sector
;   DH - head
;   DL - drive number
;   ES:BX - buffer
ide_read:
	push ax

	call ide_clear_irq_flag
	call ide_send_chs

	; send read command
	mov al, IDE_HDD_READ
	mov dx, IDE_PORT_CMD
	out dx, al

	pop ax

ide_read_loop:
	or al, al
	jz ide_read_done
	call ide_wait_irq
	call ide_wait
	jc ide_read_timeout
	mov cx, 256
	mov dx, IDE_PORT_DATA
	push ax
ide_read_data:
	in ax, dx
	mov [es:bx], ax
	add bx, 2
	loop ide_read_data
	pop ax
	sub al, 1
	jmp ide_read_loop
ide_read_done:
	clc
	ret
ide_read_timeout:
	ret

; ide_write
; IDE HDD write
; In:
;   AL - number of sectors to write
;   CH - cylinder
;   CL - sector
;   DH - head
;   DL - drive number
;   ES:BX - buffer
ide_write:
	push ax

	call ide_clear_irq_flag
	call ide_send_chs

	; send write command
	mov al, IDE_HDD_WRITE
	mov dx, IDE_PORT_CMD
	out dx, al

	pop ax

ide_write_loop:
	or al, al
	jz ide_write_done
	call ide_wait
	jc ide_write_timeout
	mov cx, 256
	mov dx, IDE_PORT_DATA
	push ax
ide_write_data:
	mov ax, [es:bx]
	out dx, ax
	add bx, 2
	loop ide_write_data
	call ide_wait_irq		; per-sector completion IRQ
	pop ax
	sub al, 1
	jmp ide_write_loop
ide_write_done:
	clc
	ret
ide_write_timeout:
	ret

; ide_read_lba28
; Read one 512-byte sector from Primary Master IDE HDD using LBA28 [ATA2].
; In:
;   DX:AX - LBA[31:0] (only lower 28 bits used)
;   ES:BX - destination buffer
; Out:
;   CF = 0 - ok, CF = 1 - timeout
ide_read_lba28:
	push ax
	push bx
	push cx
	push dx
	push si

	mov si, dx		; save LBA[31:16]
	mov cx, ax		; save LBA[15:0]

	call ide_clear_irq_flag

	mov al, 1
	mov dx, IDE_PORT_COUNT
	out dx, al

	mov al, cl		; LBA[7:0]
	mov dx, IDE_PORT_SECTOR
	out dx, al

	mov al, ch		; LBA[15:8]
	mov dx, IDE_PORT_CYL_LOW
	out dx, al

	mov ax, si
	mov dx, IDE_PORT_CYL_HIGH
	out dx, al		; LBA[23:16]

	mov al, ah
	and al, 0x0F
	or al, 0xE0		; Master, LBA mode, LBA[27:24]
	mov dx, IDE_PORT_HEAD_DRV_LBA
	out dx, al

	mov al, IDE_HDD_READ
	mov dx, IDE_PORT_CMD
	out dx, al

	call ide_wait_irq
	call ide_wait
	jc .fail

	mov cx, 256
	mov dx, IDE_PORT_DATA
.data:
	in ax, dx
	mov [es:bx], ax
	add bx, 2
	loop .data
	clc
	jmp .done
.fail:
	stc
.done:
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	ret

; ide_write_lba28
; Write one 512-byte sector from ES:BX to Primary Master using LBA28.
; In:
;   DX:AX - 32-bit LBA (bits 27:0 used)
;   ES:BX - source buffer
; Out:
;   CF = 0 on success, CF = 1 on error
ide_write_lba28:
	push ax
	push bx
	push cx
	push dx
	push si

	mov si, dx		; save LBA[31:16]
	mov cx, ax		; save LBA[15:0]

	call ide_clear_irq_flag

	mov al, 1
	mov dx, IDE_PORT_COUNT
	out dx, al

	mov al, cl		; LBA[7:0]
	mov dx, IDE_PORT_SECTOR
	out dx, al

	mov al, ch		; LBA[15:8]
	mov dx, IDE_PORT_CYL_LOW
	out dx, al

	mov ax, si
	mov dx, IDE_PORT_CYL_HIGH
	out dx, al		; LBA[23:16]

	mov al, ah
	and al, 0x0F
	or al, 0xE0		; Master, LBA mode, LBA[27:24]
	mov dx, IDE_PORT_HEAD_DRV_LBA
	out dx, al

	mov al, IDE_HDD_WRITE
	mov dx, IDE_PORT_CMD
	out dx, al

	call ide_wait
	jc .fail

	mov cx, 256
	mov dx, IDE_PORT_DATA
.data:
	mov ax, [es:bx]
	out dx, ax
	add bx, 2
	loop .data
	call ide_wait_irq
	clc
	jmp .done
.fail:
	stc
.done:
	pop si
	pop dx
	pop cx
	pop bx
	pop ax
	ret

; ide_identify_lba_sectors
; Query Primary Master ATA IDENTIFY (0xEC) words 60-61 (LBA28 sector count).
; Out:
;   DX:AX - total addressable sectors
;   CF = 0 - ok, CF = 1 - timeout
ide_identify_lba_sectors:
	push bx
	push cx
	push si
	push di

	call ide_clear_irq_flag
	mov al, 0xA0		; Master
	mov dx, IDE_PORT_HEAD_DRV_LBA
	out dx, al

	mov al, 0xEC		; IDENTIFY DEVICE
	mov dx, IDE_PORT_CMD
	out dx, al

	call ide_wait
	jc .fail

	xor bx, bx		; word index
	xor si, si		; word 60 (lo)
	xor di, di		; word 61 (hi)
	mov cx, 256
	mov dx, IDE_PORT_DATA
.loop:
	in ax, dx
	cmp bx, 60
	jne .chk61
	mov si, ax
.chk61:
	cmp bx, 61
	jne .next
	mov di, ax
.next:
	inc bx
	loop .loop
	mov ax, si
	mov dx, di
	clc
	jmp .done
.fail:
	xor ax, ax
	xor dx, dx
	stc
.done:
	pop di
	pop si
	pop cx
	pop bx
	ret

; atapi_wait_drq
; Waits for Primary ATAPI device DRQ=1 or ERR=1.
; Out: CF=0 if DRQ, CF=1 on ERR/timeout.
atapi_wait_drq:
	push ax
	push cx
	push dx
	mov cx, 65535
	mov dx, IDE_PORT_STATUS
.loop:
	in al, dx
	test al, 0x01			; ERR?
	jnz .err
	test al, IDE_STATUS_DRQ
	jnz .ok
	loop .loop
.err:
	stc
	jmp .done
.ok:
	clc
.done:
	pop dx
	pop cx
	pop ax
	ret

; atapi_read_sector
; Read one 2048-byte CD-ROM sector from Primary Slave (IDE1, 0xB0) via ATAPI READ(10).
; In:
;   DX:AX = 32-bit CD-ROM LBA
;   ES:BX = 2048-byte destination buffer
; Out:
;   CF = 0 on success (BX preserved), CF = 1 on error
atapi_read_sector:
	push ax
	push bx
	push cx
	push dx
	push di

	push dx				; [sp+2] = LBA high 16
	push ax				; [sp+0] = LBA low 16

	; Select Primary Slave (0xB0)
	mov dx, IDE_PORT_HEAD_DRV_LBA
	mov al, 0xB0
	out dx, al

	; Quick check if controller/drive responds (0xFF or 0x00 = absent)
	mov dx, IDE_PORT_STATUS
	in al, dx
	cmp al, 0xFF
	je .fail_pop2
	or al, al
	jz .fail_pop2

	; FEATURES = 0, BYTE_COUNT = 2048 (0x0800)
	mov dx, 0x1F1
	xor al, al
	out dx, al
	mov dx, IDE_PORT_CYL_LOW
	out dx, al
	mov dx, IDE_PORT_CYL_HIGH
	mov al, 0x08
	out dx, al

	; Issue ATAPI PACKET (0xA0)
	mov dx, IDE_PORT_CMD
	mov al, 0xA0
	out dx, al

	call atapi_wait_drq
	jc .fail_pop2

	pop ax				; LBA[15:0]
	pop cx				; LBA[31:16] -> CX
	push ax

	; Send 12-byte READ(10) CDB as 6 little-endian 16-bit words
	mov dx, IDE_PORT_DATA
	mov ax, 0x0028			; CDB[0]=0x28 READ(10), CDB[1]=0
	out dx, ax

	mov al, ch			; CDB[2]=LBA[31:24], CDB[3]=LBA[23:16]
	mov ah, cl
	out dx, ax

	pop ax				; restore LBA[15:0]
	xchg al, ah			; CDB[4]=LBA[15:8], CDB[5]=LBA[7:0]
	out dx, ax

	xor ax, ax			; CDB[6]=0, CDB[7]=0
	out dx, ax

	mov ax, 0x0001			; CDB[8]=1 sector, CDB[9]=0
	out dx, ax

	xor ax, ax			; CDB[10]=0, CDB[11]=0
	out dx, ax

	call atapi_wait_drq
	jc .fail

	; Read 1024 words (2048 bytes)
	mov cx, 1024
	mov dx, IDE_PORT_DATA
	mov di, bx
.rd_loop:
	in ax, dx
	mov [es:di], ax
	add di, 2
	loop .rd_loop

	clc
	jmp .done

.fail_pop2:
	add sp, 4
.fail:
	stc
.done:
	pop di
	pop dx
	pop cx
	pop bx
	pop ax
	ret
