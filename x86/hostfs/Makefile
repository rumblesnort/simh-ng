# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

NASM   ?= nasm
PYTHON ?= python3
COM    ?= build/hostfs.com
VXD    ?= build/hostfs.vxd
SYS    ?= build/hostfs.sys

.PHONY: all clean

all: $(COM) $(VXD) $(SYS)

$(COM): hostfs.asm
	@mkdir -p $(dir $(COM))
	$(NASM) -f bin -Werror hostfs.asm -o $(COM)

build/hostfs_vxd.o: hostfs_vxd.asm
	@mkdir -p build
	$(NASM) -f elf32 -Werror hostfs_vxd.asm -o $@

$(VXD): build/hostfs_vxd.o mk_vxd.py
	$(PYTHON) mk_vxd.py $< $@

build/hostfs_sys.o: hostfs_sys.asm
	@mkdir -p build
	$(NASM) -f elf32 -Werror hostfs_sys.asm -o $@

$(SYS): build/hostfs_sys.o mk_sys.py
	$(PYTHON) mk_sys.py $< $@

clean:
	rm -rf build
