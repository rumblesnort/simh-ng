# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
ASM = python3 ../../PALcode/tools/alpha_asm.py --arch ev6
SIM = ../../../BIN/clipper

BUILD_DIR = build
TEST_BUILD = tests/build

.PHONY: all clean test

all: $(BUILD_DIR)/pal_ev6_osf1.bin $(BUILD_DIR)/pal_ev6_vms.bin $(BUILD_DIR)/clipper_fw.bin $(BUILD_DIR)/clipper_fw.elf $(TEST_BUILD)/pal_ev6_verify.bin

$(BUILD_DIR)/pal_ev6_osf1.bin: ../../PALcode/src/pal_ev6_osf1.S ../../PALcode/include/ev6_ipr.inc ../../PALcode/include/alpha_pal_arch.inc ../../PALcode/tools/alpha_asm.py
	@mkdir -p $(BUILD_DIR)
	$(ASM) -o $@ --base 0x0 $<

$(BUILD_DIR)/pal_ev6_vms.bin: ../../PALcode/src/pal_ev6_vms.S ../../PALcode/include/ev6_ipr.inc ../../PALcode/include/alpha_pal_arch.inc ../../PALcode/tools/alpha_asm.py
	@mkdir -p $(BUILD_DIR)
	$(ASM) -o $@ --base 0x0 $<

$(BUILD_DIR)/clipper_fw.bin: src/clipper_fw.S src/entry_srom.S src/entry_resident.S src/resident_fw.S src/clipper_srm.S include/clipper_hw.inc $(BUILD_DIR)/pal_ev6_osf1.bin $(BUILD_DIR)/pal_ev6_vms.bin ../../PALcode/tools/alpha_asm.py
	@mkdir -p $(BUILD_DIR)
	$(ASM) -o $@ --base 0x10000 $<

$(BUILD_DIR)/clipper_fw.elf: src/clipper_fw.S src/entry_srom.S src/entry_resident.S src/resident_fw.S src/clipper_srm.S include/clipper_hw.inc $(BUILD_DIR)/pal_ev6_osf1.bin $(BUILD_DIR)/pal_ev6_vms.bin ../../PALcode/tools/alpha_asm.py
	@mkdir -p $(BUILD_DIR)
	$(ASM) -o $@ --format elf64 --base 0x10000 --entry-sym _srom_entry $<

$(TEST_BUILD)/pal_ev6_verify.bin: tests/pal_ev6_verify.S include/clipper_hw.inc ../../PALcode/tools/alpha_asm.py
	@mkdir -p $(TEST_BUILD)
	$(ASM) -o $@ --base 0x200000 $<

test: all
	python3 tests/run_clipper_tests.py

clean:
	rm -rf $(BUILD_DIR) $(TEST_BUILD)
