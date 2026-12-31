# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
PYTHON ?= python3
PALCODE_DIR := ../../PALcode
ASM    := $(PYTHON) $(PALCODE_DIR)/tools/alpha_asm.py
SIMH   ?= ../../../BIN/miata

BUILD_DIR := build
RES_BIN   := $(BUILD_DIR)/resident_fw.bin
RES_MAP   := $(BUILD_DIR)/resident_fw.map
FW_BIN    := $(BUILD_DIR)/miata_fw.bin
FW_ELF    := $(BUILD_DIR)/miata_fw.elf
FW_LST    := $(BUILD_DIR)/miata_fw.lst
FW_MAP    := $(BUILD_DIR)/miata_fw.map
ARC_RES_BIN := $(BUILD_DIR)/arc_resident.bin
ARC_RES_MAP := $(BUILD_DIR)/arc_resident.map
ARC_FW_BIN  := $(BUILD_DIR)/miata_arc_fw.bin
ARC_FW_MAP  := $(BUILD_DIR)/miata_arc_fw.map

.PHONY: all clean test test-vga test-regress test-nt test-arc

all: $(FW_BIN) $(FW_ELF) $(ARC_FW_BIN)

$(RES_BIN): src/resident_fw.S $(PALCODE_DIR)/src/pal_*.S src/entry_resident.S $(PALCODE_DIR)/src/srm_console.S include/*.inc $(PALCODE_DIR)/include/*.inc $(PALCODE_DIR)/tools/alpha_asm.py
	$(ASM) src/resident_fw.S -o $@ --format bin --base 0x010000 --symmap $(RES_MAP)

$(FW_BIN): $(RES_BIN) src/miata_fw.S src/entry_srom.S include/*.inc $(PALCODE_DIR)/include/*.inc $(PALCODE_DIR)/tools/alpha_asm.py
	$(ASM) src/miata_fw.S -o $@ --format bin --base 0x400000 --listing $(FW_LST) --symmap $(FW_MAP)

$(FW_ELF): $(RES_BIN) src/miata_fw.S src/entry_srom.S include/*.inc $(PALCODE_DIR)/include/*.inc $(PALCODE_DIR)/tools/alpha_asm.py
	$(ASM) src/miata_fw.S -o $@ --format elf64 --base 0x400000 --entry-sym _srm_entry

$(ARC_RES_BIN): arc/arc_resident.S arc/*.S arc/*.inc $(PALCODE_DIR)/src/pal_nt.S $(PALCODE_DIR)/include/*.inc include/*.inc $(PALCODE_DIR)/tools/alpha_asm.py
	$(ASM) arc/arc_resident.S -o $@ --format bin --base 0x008000 --symmap $(ARC_RES_MAP)

$(ARC_FW_BIN): $(ARC_RES_BIN) arc/arc_rom.S $(PALCODE_DIR)/tools/alpha_asm.py
	$(ASM) arc/arc_rom.S -o $@ --format bin --base 0x400000 --symmap $(ARC_FW_MAP)

test: all
	$(PYTHON) tests/run_pal_tests.py --simh $(SIMH) --fw-bin $(FW_BIN) --fw-elf $(FW_ELF)
	$(PYTHON) tests/test_miata_vga.py --simh $(SIMH) --fw-bin $(FW_BIN) --no-os

test-vga: all
	$(PYTHON) tests/test_miata_vga.py --simh $(SIMH) --fw-bin $(FW_BIN)

test-regress: all
	$(PYTHON) tests/run_pal_tests.py --simh $(SIMH) --fw-bin $(FW_BIN) --fw-elf $(FW_ELF)
	$(PYTHON) tests/test_miata_vga.py --simh $(SIMH) --fw-bin $(FW_BIN)

test-nt: all
	$(PYTHON) tests/test_pal_nt.py --simh $(SIMH)

test-arc: all
	$(PYTHON) tests/test_arc_boot.py --simh $(SIMH) --fw-bin $(ARC_FW_BIN)

clean:
	rm -rf $(BUILD_DIR) tests/build
