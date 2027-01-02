# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

PYTHON ?= python3
ASM    := $(PYTHON) ../../kn05/firmware/tools/mips_asm.py

BUILD_DIR := build
PROM_BIN  := $(BUILD_DIR)/ip27_prom.bin
PROM_MAP  := $(BUILD_DIR)/ip27_prom.map

.PHONY: all clean

all: $(PROM_BIN)

$(PROM_BIN): ip27_prom.S ../../kn05/firmware/tools/mips_asm.py Makefile
	@mkdir -p $(BUILD_DIR)
	$(ASM) ip27_prom.S -o $@ --base 0xBFC00000 --big-endian --symmap $(PROM_MAP)

clean:
	rm -rf $(BUILD_DIR)
