# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Clean-room Makefile for building the 64 KB x86 BIOS ROM image (bios_simh.bin)
# from x86/BIOS/ sources using NASM on macOS and Linux.

NASM   ?= nasm
PYTHON ?= python3
BOARD  ?= 440fx_ppro
ifeq ($(BOARD),440fx_ppro)
OUT    ?= build/bios_simh.bin
BOARD_FLAGS := -DBOARD_INC='"boards/440fx_ppro.inc"'
else
OUT    ?= build/bios_$(BOARD).bin
BOARD_FLAGS := -DBOARD_INC='"boards/$(BOARD).inc"'
endif

SRCS := \
	bios.asm \
	config.inc \
	ioports.inc \
	boards/$(BOARD).inc \
	console.asm \
	data/biosdata.asm \
	data/cgafont.asm \
	data/video_init.asm \
	drivers/a20.asm \
	drivers/fdc.asm \
	drivers/i8042.asm \
	drivers/ide.asm \
	drivers/optrom.asm \
	drivers/pic.asm \
	drivers/setup.asm \
	isr/traps.asm \
	isr/int08_timer.asm \
	isr/int09_keyboard.asm \
	isr/int0c_comm.asm \
	isr/int10_video.asm \
	isr/int10_video_setmode.asm \
	isr/int10_video_svga.asm \
	isr/int10_video_text.asm \
	isr/int11.asm \
	isr/int12.asm \
	isr/int13_disk.asm \
	isr/int14_comm.asm \
	isr/int15_at.asm \
	isr/int16_keyboard.asm \
	isr/int17.asm \
	isr/int19.asm \
	isr/int1a_rtc.asm

.PHONY: all clean

all: $(OUT)

$(OUT): $(SRCS)
	@mkdir -p $(dir $(OUT))
	$(NASM) -f bin -Werror $(BOARD_FLAGS) bios.asm -o $(OUT)
	@$(PYTHON) -c 'import os, sys; sz = os.path.getsize(sys.argv[1]); assert sz == 65536, f"Expected 65536 bytes, got {sz}"; print(f"Built {sys.argv[1]} ({sz} bytes)")' $(OUT)

clean:
	rm -rf build
