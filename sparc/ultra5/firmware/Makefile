# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

PYTHON ?= python3
ASM    := $(PYTHON) tools/sparc_asm.py
SIMH   ?= ../../../BIN/ultra5

BUILD_DIR := build
PROM_BIN  := $(BUILD_DIR)/ultra5_prom.bin

.PHONY: all clean test

all: $(PROM_BIN)

$(PROM_BIN): src/ultra5_prom.S src/ofw_cif.S src/ofw_hostfs.S src/ofw_blk.S src/ofw_fs.S src/ofw_boot.S src/ofw_devboot.S src/ofw_inflate.S src/ofw_bootfs.S tools/sparc_asm.py Makefile
	@mkdir -p $(BUILD_DIR)
	$(ASM) src/ultra5_prom.S -o $@ --base 0x1FFF0000000

test: all
	$(PYTHON) tests/test_sparc_asm.py
	$(PYTHON) tests/run_sparc_tests.py --simh $(SIMH) --prom-bin $(PROM_BIN)

clean:
	rm -rf $(BUILD_DIR)
