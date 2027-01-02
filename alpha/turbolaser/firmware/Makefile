# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
PYTHON ?= python3
PALCODE_DIR := ../../PALcode
ASM    := $(PYTHON) $(PALCODE_DIR)/tools/alpha_asm.py

BUILD_DIR := build
FW_BIN    := $(BUILD_DIR)/turbolaser_fw.bin
FW_ELF    := $(BUILD_DIR)/turbolaser_fw.elf
FW_MAP    := $(BUILD_DIR)/turbolaser_fw.map

.PHONY: all clean

all: $(FW_BIN) $(FW_ELF)

$(FW_BIN): src/resident_fw.S src/entry_resident.S src/turbolaser_srm.S include/*.inc $(PALCODE_DIR)/src/pal_*.S $(PALCODE_DIR)/include/*.inc $(PALCODE_DIR)/tools/alpha_asm.py
	@mkdir -p $(BUILD_DIR)
	$(ASM) src/resident_fw.S -o $@ --format bin --base 0x010000 --symmap $(FW_MAP)

$(FW_ELF): src/resident_fw.S src/entry_resident.S src/turbolaser_srm.S include/*.inc $(PALCODE_DIR)/src/pal_*.S $(PALCODE_DIR)/include/*.inc $(PALCODE_DIR)/tools/alpha_asm.py
	@mkdir -p $(BUILD_DIR)
	$(ASM) src/resident_fw.S -o $@ --format elf64 --base 0x010000 --entry-sym _srm_entry

clean:
	rm -rf $(BUILD_DIR)
