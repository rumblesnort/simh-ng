# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

PYTHON ?= python3
ASM    := $(PYTHON) tools/mips_asm.py
SIMH   ?= ../../../BIN/ds5900

BUILD_DIR := build
REX_BIN   := $(BUILD_DIR)/kn05_rex.bin
REX_MAP   := $(BUILD_DIR)/kn05_rex.map
KMIN_BIN  := $(BUILD_DIR)/kmin_rex.bin
XINE_BIN  := $(BUILD_DIR)/xine_rex.bin
KN02_BIN  := $(BUILD_DIR)/kn02_rex.bin
KN01_BIN  := $(BUILD_DIR)/kn01_rex.bin
KN230_BIN := $(BUILD_DIR)/kn230_rex.bin
KN210_BIN  := $(BUILD_DIR)/kn210_rex.bin
KN5800_BIN := $(BUILD_DIR)/kn5800_rex.bin
NEWS5000_BIN := $(BUILD_DIR)/news5000_rom.bin
IP22_BIN := $(BUILD_DIR)/ip22_arcs.bin
MAGNUM_BIN := $(BUILD_DIR)/magnum_arc.bin

.PHONY: all clean test test-asm test-fb test-hostfs test-regress

all: $(REX_BIN) $(KMIN_BIN) $(XINE_BIN) $(KN02_BIN) $(KN01_BIN) $(KN230_BIN) $(KN210_BIN) $(KN5800_BIN) $(NEWS5000_BIN) $(IP22_BIN) $(MAGNUM_BIN)

$(REX_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 --symmap $(REX_MAP)

$(KMIN_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def SLOT3_BASE=0xBC000000 \
		--def SCC_CON_CTL=0xBC180000 --def SCC_CON_DATA=0xBC180004 \
		--def TC_SLOT_BASE=0xB0000000 --def TC_SLOT_SHIFT=26 --def TC_SLOT_SIZE_MB=64 \
		--def SYSID_VAL=0x82030201 --def MAX_RAM=0x08000000

$(XINE_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def SLOT3_BASE=0xBC000000 \
		--def SCC_CON_CTL=0xBC100000 --def SCC_CON_DATA=0xBC100004 \
		--def TC_SLOT_BASE=0xB0000000 --def TC_SLOT_SHIFT=26 --def TC_SLOT_SIZE_MB=64 \
		--def SYSID_VAL=0x82070201 --def MAX_RAM=0x02800000

$(KN02_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def CON_MODE_DZ=1 --def DMA_MODE_PMAZ=1 \
		--def ASC_BASE=0xBF400000 \
		--def TC_SLOT_BASE=0xBE000000 --def TC_SLOT_SHIFT=22 --def TC_SLOT_SIZE_MB=4 \
		--def SYSID_VAL=0x82020201 --def MAX_RAM=0x1E000000

$(KN01_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def CON_MODE_DZ=1 --def DZ_BASE=0xBC000000 \
		--def DMA_MODE_SII=1 --def SII_GAP4=0 \
		--def SYSID_VAL=0x82010201 --def MAX_RAM=0x01800000

$(KN230_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def CON_MODE_DZ=1 --def DZ_BASE=0xBC000000 --def DZ_TCR_VAL=0x0001 \
		--def DMA_MODE_SII=1 --def SII_GAP4=1 \
		--def SYSID_VAL=0x820C0201 --def MAX_RAM=0x08000000

$(KN210_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def CON_MODE_SSC=1 --def DMA_MODE_UQ=1 \
		--def SYSID_VAL=0x82060201 --def MAX_RAM=0x08000000

$(KN5800_BIN): src/kn05_rex.S tools/mips_asm.py Makefile
	$(ASM) src/kn05_rex.S -o $@ --base 0xBFC00000 \
		--def CON_MODE_SSC=1 --def DMA_MODE_UQ=1 --def UQ_BASE=0xB1A80040 \
		--def UQ_SA_OFF=4 --def HAS_CCA=1 \
		--def SYSID_VAL=0x82050201 --def MAX_RAM=0x10000000

$(NEWS5000_BIN): ../../news/firmware/news5000_rom.S tools/mips_asm.py Makefile
	$(ASM) ../../news/firmware/news5000_rom.S -o $@ --base 0xBFC00000 --big-endian

$(IP22_BIN): ../../ip22/firmware/ip22_arcs.S tools/mips_asm.py Makefile
	$(ASM) ../../ip22/firmware/ip22_arcs.S -o $@ --base 0xBFC00000 --big-endian

$(MAGNUM_BIN): ../../magnum/firmware/magnum_arc.S tools/mips_asm.py Makefile
	$(ASM) ../../magnum/firmware/magnum_arc.S -o $@ --base 0xBFC00000

test-asm:
	$(PYTHON) tests/test_mips_asm.py

test: all test-asm
	$(PYTHON) tests/run_mips_tests.py --simh $(SIMH) --rex-bin $(REX_BIN)

test-fb: $(REX_BIN) $(KN02_BIN) $(KN01_BIN) $(XINE_BIN)
	$(PYTHON) tests/test_mips_fb.py

test-hostfs: $(REX_BIN) $(NEWS5000_BIN) $(IP22_BIN) $(MAGNUM_BIN)
	$(PYTHON) tests/test_hostfs.py

test-regress: all
	$(PYTHON) tests/run_regress.py --simh $(SIMH) --rex-bin $(REX_BIN)

clean:
	rm -rf $(BUILD_DIR)
