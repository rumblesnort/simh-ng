# Makefile for DEC 3000 (KN15AA) Clean-Room SRM Firmware
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

ASM = python3 ../../PALcode/tools/alpha_asm.py
BUILD = build

all: $(BUILD)/dec3000_fw.bin $(BUILD)/dec3000_fw.elf

$(BUILD):
	mkdir -p $(BUILD)

FW_DEPS = src/resident_fw.S src/entry_resident.S src/dec3000_srm.S include/dec3000_hw.inc \
	../../PALcode/src/pal_console.S ../../PALcode/src/pal_osf1.S ../../PALcode/src/pal_vms.S \
	../../PALcode/include/ev5_ipr.inc ../../PALcode/include/alpha_pal_arch.inc \
	../../PALcode/include/pal_board_dec3000.inc ../../PALcode/tools/alpha_asm.py

$(BUILD)/dec3000_fw.bin: $(FW_DEPS) | $(BUILD)
	$(ASM) src/resident_fw.S -o $@ --format bin --base 0x010000 --symmap $(BUILD)/dec3000_fw.map

$(BUILD)/dec3000_fw.elf: $(FW_DEPS) | $(BUILD)
	$(ASM) src/resident_fw.S -o $@ --format elf64 --base 0x010000 --entry-sym _srm_entry

clean:
	rm -rf $(BUILD)
