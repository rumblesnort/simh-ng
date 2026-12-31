; Modified for simh-ng (Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)); upstream b-dmitry1/BIOS (MIT).
; [IBM-PCAT] INT 19h: Bootstrap Loader - re-attempt boot cleanly instead of halting.
int19:
	cli
	cld
	jmp (START_SEGMENT):start
