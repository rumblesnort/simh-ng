# Copyright (c) 2026 Richard Fogle
# SPDX-License-Identifier: BSD-3-Clause

NASM   ?= nasm
PYTHON ?= python3
COM    ?= build/hostfs.com
VXD    ?= build/hostfs.vxd

.PHONY: all clean

all: $(COM) $(VXD)

$(COM): hostfs.asm
	@mkdir -p $(dir $(COM))
	$(NASM) -f bin -Werror hostfs.asm -o $(COM)

build/hostfs_vxd.o: hostfs_vxd.asm
	@mkdir -p build
	$(NASM) -f elf32 -Werror hostfs_vxd.asm -o $@

$(VXD): build/hostfs_vxd.o mk_vxd.py
	$(PYTHON) mk_vxd.py $< $@

clean:
	rm -rf build
