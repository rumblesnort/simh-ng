# Copyright (c) 2026 Richard Fogle
# SPDX-License-Identifier: BSD-3-Clause

NASM ?= nasm
OUT  ?= build/hostfs.com

.PHONY: all clean

all: $(OUT)

$(OUT): hostfs.asm
	@mkdir -p $(dir $(OUT))
	$(NASM) -f bin -Werror hostfs.asm -o $(OUT)

clean:
	rm -rf build
