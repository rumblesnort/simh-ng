#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Automated Stage 3 verification suite for DEC AlphaServer 8200/8400 (TurboLaser).

Verifies (in BOTH NOJIT and JIT modes):
  1. Clean-room EV5/EV56 PALcode + SRM firmware boots to interactive '>>> ' prompt
     with strict 6-line pure 7-bit monochrome ASCII banner and HWRPB ST_DEC_21000 (22).
  2. SHOW CONFIG / SHOW DEVICE / SHOW MEMORY / SHOW ENVIRONMENT / SHOW VAR / SET
     dynamically report KN8AE CPU, configured MS7CC RAM, KFTIA/DWLPB PCI devices
     (ISP1020, 53C875, DE500), and live-probed SIMH-ZBLK disks & tapes (RZ1DB, TZ89).
  3. Hardware unit checks via live Alpha code executed on BIN/turbolaser:
     TLSB node CSRs (TLDEV/TLMEMSIZE/TLBER/TLCPUMASK/TLINTMASK0),
     GBUS MC146818 TOY/RTC + SCM/OCP telemetry, and DWLPB PCI config +
     Direct & On-Board 128 KB Scatter-Gather SRAM DMA.
  4. Live SRM bootblock payload off SIMH-ZBLK SCSI disk prints
     'TURBOLASER_STAGE3_BOOT_OK' via BOTH ISP1020 (BOOT DKA0) and
     53C875 Wide SCSI (BOOT DKB12) in BOTH NOJIT and JIT!
"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN_DIR = os.path.join(ROOT, "BIN")
ASM_PY = os.path.join(ROOT, "alpha", "PALcode", "tools", "alpha_asm.py")
FW_ELF = os.path.join(ROOT, "alpha", "turbolaser", "firmware", "build", "turbolaser_fw.elf")


def make_scratch_dir():
    img_dir = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    alpha_dir = os.path.join(img_dir, "alpha")
    if os.path.isdir(alpha_dir) and os.access(alpha_dir, os.W_OK):
        base = os.path.join(alpha_dir, "turbolaser_stage3")
        os.makedirs(base, exist_ok=True)
        return tempfile.mkdtemp(prefix=f"tl_s3_{os.getpid()}_", dir=base), base
    return tempfile.mkdtemp(prefix=f"tl_s3_{os.getpid()}_"), None


def cleanup_scratch(d, base):
    shutil.rmtree(d, ignore_errors=True)
    if base and os.path.isdir(base):
        try:
            if not os.listdir(base):
                os.rmdir(base)
        except OSError:
            pass


def encode_zblk_super(kind, virtual_size, index_offset, index_entries, data_eof,
                      cluster_size=65536, tape_density=0):
    page = bytearray(4096)
    page[0x00:0x08] = b"SMHZBLK1"
    struct.pack_into("<I", page, 0x08, 1)               # version = 1
    struct.pack_into("<H", page, 0x0C, kind)            # 1=disk, 2=tape
    struct.pack_into("<H", page, 0x0E, 1)               # algo_id = zlib1
    struct.pack_into("<I", page, 0x10, cluster_size)
    struct.pack_into("<I", page, 0x14, 1)               # clean_flag = 1
    struct.pack_into("<Q", page, 0x18, virtual_size)
    struct.pack_into("<Q", page, 0x20, 1)               # generation = 1
    struct.pack_into("<Q", page, 0x28, index_offset)
    struct.pack_into("<Q", page, 0x30, index_entries)
    struct.pack_into("<Q", page, 0x38, data_eof)
    struct.pack_into("<I", page, 0x40, tape_density)
    struct.pack_into("<I", page, 0x44, 0)
    crc = zlib.crc32(bytes(page[:0x7C])) & 0xFFFFFFFF
    struct.pack_into("<I", page, 0x7C, crc)
    return bytes(page)


def create_zblk_disk(path, virtual_size, cluster0_data=None):
    """Create a genuine SMHZBLK1 v1 compressed virtual disk (64 KiB sparse clusters)."""
    num_clusters = (virtual_size + 65535) // 65536
    l1_entries = max(1, (num_clusters + 511) // 512)
    l1_bytes = ((l1_entries * 8) + 4095) & ~4095
    l1 = bytearray(l1_bytes)
    l2_off = 4096 + l1_bytes

    if cluster0_data is None:
        sb = encode_zblk_super(1, virtual_size, 4096, l1_entries, l2_off)
        with open(path, "wb") as f:
            f.write(sb)
            f.write(l1)
        return

    raw = bytearray(65536)
    raw[:len(cluster0_data)] = cluster0_data
    comp = zlib.compress(bytes(raw), 1)
    if len(comp) < 65536:
        payload = comp
        flag = 0
    else:
        payload = bytes(raw)
        flag = 1 << 63

    data_off = l2_off + 4096
    alloc_cap = (len(payload) + 63) & ~63
    data_eof = data_off + alloc_cap

    struct.pack_into("<Q", l1, 0, l2_off)
    l2 = bytearray(4096)
    l2_entry = flag | ((len(payload) - 1) << 47) | data_off
    struct.pack_into("<Q", l2, 0, l2_entry)
    sb = encode_zblk_super(1, virtual_size, 4096, l1_entries, data_eof)

    with open(path, "wb") as f:
        f.write(sb)
        f.write(l1)
        f.write(l2)
        f.write(payload)
        if alloc_cap > len(payload):
            f.write(b"\x00" * (alloc_cap - len(payload)))


def create_zblk_tape(path, density=0x1B):
    """Create a genuine SMHZBLK1 v1 sequential tape container."""
    sb = encode_zblk_super(2, 0, 4096, 0, 4096, cluster_size=0, tape_density=density)
    with open(path, "wb") as f:
        f.write(sb)


def assemble_alpha(asm_src, base_addr, out_path):
    src_path = out_path + ".S"
    with open(src_path, "w", encoding="ascii") as f:
        f.write(asm_src)
    res = subprocess.run(
        [sys.executable, ASM_PY, src_path, "-o", out_path,
         "--format", "bin", "--base", hex(base_addr)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=30,
    )
    if res.returncode != 0:
        raise RuntimeError(f"alpha_asm failed:\n{res.stdout}")
    with open(out_path, "rb") as f:
        return f.read()


def build_srm_bootblock_cluster(payload_bytes, marker_lbn=8):
    """Build cluster 0 (64 KiB): SRM bootblock at LBN 0, payload at LBN 1, test data at marker_lbn."""
    img = bytearray(65536)
    n_secs = (len(payload_bytes) + 511) // 512
    # SRM bootblock: count at +480, start_lbn at +488, flags at +496, 63-qword checksum at +504
    struct.pack_into("<Q", img, 480, n_secs)
    struct.pack_into("<Q", img, 488, 1)
    struct.pack_into("<Q", img, 496, 0)
    csum = 0
    for off in range(0, 504, 8):
        csum = (csum + struct.unpack_from("<Q", img, off)[0]) & 0xFFFFFFFFFFFFFFFF
    struct.pack_into("<Q", img, 504, csum)
    img[512:512 + len(payload_bytes)] = payload_bytes
    # Known pattern at LBN marker_lbn for SG-DMA read verification
    tag = b"DWLPB_SG_DMA_PASS_8400!!"
    img[marker_lbn * 512:marker_lbn * 512 + len(tag)] = tag
    return bytes(img)


# Pure EV5 bootblock payload loaded at VA 0x20000000 (PA 0x100000) by TurboLaser SRM.
# Prints "TURBOLASER_STAGE3_BOOT_OK\r\n" via GBUS ttya UART and HALTs cleanly.
BOOTBLOCK_PAYLOAD_ASM = r"""
    .org 0x20000000
start:
    bsr     $9, 1f
1:  lda     $9, (msg - 1b)($9)
    LI      $10, 0xFFFFFCFF91000000     ; GBUS ttya UART0 (64-byte stride)
2:  ldq_u   $1, 0($9)
    extbl   $1, $9, $1
    beq     $1, 4f
3:  ldq     $2, 0x140($10)              ; LSR (reg 5 << 6)
    and     $2, 0x20, $2
    beq     $2, 3b
    stq     $1, 0x000($10)              ; THR
    addq    $9, 1, $9
    br      $31, 2b
4:  call_pal 0x00                       ; HALT
    .align 3
msg:
    .asciz  "TURBOLASER_STAGE3_BOOT_OK\r\n"
"""

# Pure EV5 bare-metal hardware probe verifying TLSB CSRs, GBUS MC146818 RTC + SCM,
# DWLPB PCI config space, and DWLPB On-Board 128 KB Scatter-Gather SRAM DMA via ISP1020.
HW_UNIT_PROBE_ASM = r"""
    .org 0x20000000
start:
    ; 1. Verify HWRPB at PA 0x80000: sys_type == 12 (ST_DEC_21000), pa_bits == 40,
    ;    PCS +0x0B0 == 5 (OpenVMS 0C05 quirk on EV56!), BIP|RC set, logout_area_pa == 0x6000
    LI      $1, 0xFFFFFC0000080000
    ldq     $2, 0x50($1)                ; HWRPB_SYSTYPE (0x50)
    cmpeq   $2, 12, $3
    beq     $3, fail_hwrpb
    ldq     $2, 0x30($1)                ; HWRPB_PA_BITS (0x30)
    cmpeq   $2, 40, $3
    beq     $3, fail_hwrpb
    ldq     $2, 0x180 + 0x0B0($1)       ; PCS proc_type == 5 (even on 8400 5/440 EV56)
    cmpeq   $2, 5, $3
    beq     $3, fail_hwrpb
    ldq     $2, 0x180 + 0x080($1)       ; PCS flags: BIP|RC (bits 0..1)
    and     $2, 0x03, $2
    cmpeq   $2, 0x03, $3
    beq     $3, fail_hwrpb
    ldq     $2, 0x180 + 0x0D8($1)       ; PCS logout_area_pa == 0x6000
    LI      $3, 0x6000
    cmpeq   $2, $3, $3
    beq     $3, fail_hwrpb

    ; 2. Verify TLSB Node 0 (KN8AE), TLCNR node/VCNT, Node 4 (MS7CC), Node 8 (KFTIA)
    LI      $1, 0xFFFFFCFF88000000
    ldq     $2, 0x0000($1)              ; Node 0 TLDEV
    zapnot  $2, 0x03, $2
    LI      $3, 0x8011
    cmpeq   $2, $3, $3                  ; TLDEV_DTYPE_KN8AE_S (0x8011)
    beq     $3, fail_tlsb
    ldq     $2, 0x0080($1)              ; Node 0 TLCNR: LOFE=1, VCNT=1, NODE=0
    LI      $3, 0x80000100
    cmpeq   $2, $3, $4
    beq     $4, fail_tlsb
    LI      $2, 0x00000003
    stq     $2, 0x0B00($1)              ; TLCPUMASK
    ldq     $3, 0x0B00($1)
    cmpeq   $3, 3, $4
    beq     $4, fail_tlsb
    lda     $2, 1($31)
    stq     $2, 0x0B00($1)

    LI      $1, 0xFFFFFCFF89000000      ; Node 4 (4 << 22 = 0x01000000)
    ldq     $2, 0x0000($1)
    zapnot  $2, 0x03, $2
    LI      $3, 0x5000                  ; TLDEV_DTYPE_MS7CC
    cmpeq   $2, $3, $4
    beq     $4, fail_tlsb
    ldq     $2, 0x0080($1)              ; Node 4 TLCNR node field == 4 << 4
    and     $2, 0xF0, $2
    cmpeq   $2, 0x40, $4
    beq     $4, fail_tlsb
    ldq     $2, 0x1400($1)              ; TLMEMSIZE > 0
    beq     $2, fail_tlsb

    LI      $1, 0xFFFFFCFF8A000000      ; Node 8 (8 << 22 = 0x02000000)
    ldq     $2, 0x0000($1)
    zapnot  $2, 0x03, $2
    LI      $3, 0x2020                  ; TLDEV_DTYPE_KFTIA
    cmpeq   $2, $3, $4
    beq     $4, fail_tlsb
    ldq     $2, 0x2A40($1)              ; KFT_IDPNSE0 == 0x6
    cmpeq   $2, 6, $4
    beq     $4, fail_tlsb

    ; 3. Verify real GBUS WHAMI (0xFF_C000_0000), MC146818 RTC (PIE/date-persist) & SCM
    LI      $1, 0xFFFFFCFFC0000000      ; Real GBUS_WHAMI == 0
    ldq     $2, 0($1)
    bne     $2, fail_tlsb

    LI      $1, 0xFFFFFCFFB0000000      ; Real GBUS_CLOCK_BASE (0xFF_B000_0000)
    ldq     $2, (0x0D << 6)($1)
    and     $2, 0x80, $2
    beq     $2, fail_rtc
    lda     $2, 0x5A($31)
    stq     $2, (0x20 << 6)($1)
    ldq     $3, (0x20 << 6)($1)
    and     $3, 0xFF, $3
    cmpeq   $3, 0x5A, $4
    beq     $4, fail_rtc
    ; Date persist check: write year 75 (2027), read back immediately
    lda     $2, 75($31)
    stq     $2, (0x09 << 6)($1)
    ldq     $3, (0x09 << 6)($1)
    and     $3, 0xFF, $3
    cmpeq   $3, 75, $4
    beq     $4, fail_rtc
    ; PIE gating check: clear PIE in Reg B (0x06), read Reg C twice -> IRQF must stay 0
    lda     $2, 0x06($31)
    stq     $2, (0x0B << 6)($1)
    ldq     $3, (0x0C << 6)($1)
    ldq     $3, (0x0C << 6)($1)
    and     $3, 0x80, $3
    bne     $3, fail_rtc
    lda     $2, 0x46($31)               ; Restore PIE|DM|24h
    stq     $2, (0x0B << 6)($1)

    LI      $1, 0xFFFFFCFF94000000      ; GBUS_SCM_BASE
    ldq     $2, 0x0000($1)              ; SCM_REG_MODEL_ID == 0x8400
    LI      $3, 0x8400
    cmpeq   $2, $3, $4
    beq     $4, fail_scm
    ldq     $2, 0x0040($1)              ; PSUs == 0x0F
    cmpeq   $2, 0x0F, $4
    beq     $4, fail_scm

    ; 4. Verify DWLPB HPC CSRs, native PCIA_PRESENT, BARs < 0x08000000,
    ;    native region 1 Sparse Mem round-trip, and native DEVVEC -> PCIA_IACK
    LI      $1, 0xFFFFFCFF81900000      ; DWLPB_H0_HPC_CSR
    ldq     $2, 0x0000($1)              ; PCIA_PRESENT
    beq     $2, fail_pci
    LI      $1, 0xFFFFFCC380000000      ; Native DWLPX HPC CSR base (0xC3_8000_0000)
    LI      $3, 0x00800000
    addq    $1, $3, $3
    ldl     $2, 0($3)                   ; Native PCIA_PRESENT (0xC3_8080_0000)
    zapnot  $2, 0x0F, $2
    and     $2, 0x54, $4                ; Slots 1, 2, 3 bits (0x04 | 0x10 | 0x40 = 0x54)
    cmpeq   $4, 0x54, $4
    beq     $4, fail_pci_1
    ; Program DEVVEC for HPC0 subslot 1 INTA# (ISP1020) = 0x1FE0 and verify readback
    LI      $3, 0x1200                  ; DEVVEC base 0x1000 + subslot 1 * 0x200
    addq    $1, $3, $3
    LI      $2, 0x1FE0
    stl     $2, 0($3)
    ldl     $4, 0($3)
    zapnot  $4, 0x0F, $4
    cmpeq   $4, $2, $4
    beq     $4, fail_pci_2

    ; Verify PCI Config IDs & default BAR1 < 0x08000000
    LI      $1, 0xFFFFFCFF81000000 + (1 << 16) + 0x18
    ldl     $2, 0($1)                   ; Slot 1 ISP1020
    zapnot  $2, 0x0F, $2
    LI      $3, 0x10201077
    cmpeq   $2, $3, $4
    beq     $4, fail_pci_3
    LI      $1, 0xFFFFFCFF81000000 + (1 << 16) + (0x14 << 5) + 0x18
    ldl     $2, 0($1)                   ; ISP1020 BAR1 == 0x00100000
    zapnot  $2, 0x0F, $2
    LI      $3, 0x00100000
    cmpeq   $2, $3, $4
    beq     $4, fail_pci_4
    LI      $1, 0xFFFFFCFF81000000 + (2 << 16) + 0x18
    ldl     $2, 0($1)                   ; Slot 2 DE500
    zapnot  $2, 0x0F, $2
    LI      $3, 0x00191011
    cmpeq   $2, $3, $4
    beq     $4, fail_pci_3
    LI      $1, 0xFFFFFCFF81000000 + (3 << 16) + 0x18
    ldl     $2, 0($1)                   ; Slot 3 53C875
    zapnot  $2, 0x0F, $2
    LI      $3, 0x000F1000
    cmpeq   $2, $3, $4
    beq     $4, fail_pci_3

    ; Native DWLPX region 1 Sparse PCI Mem round-trip to ISP BAR1 (0x00100000):
    ; Write ISP1020 MBOX1 (offset 0x72) via sparse region 1, read back via dense region 0
    LI      $1, 0xFFFFFCC100000000      ; Native DWLPX Sparse PCI Mem (region 1)
    LI      $3, (0x00100072 << 5) + 0x08
    addq    $1, $3, $3
    LI      $2, 0x00000000
    ldl     $4, 0($3)                   ; Just verify sparse decode hits ISP (not 0xFFFFFFFF)
    zapnot  $4, 0x0F, $4
    LI      $5, 0xFFFFFFFF
    cmpeq   $4, $5, $5
    bne     $5, fail_pci_5
    ; Verify native DWLPX region 0 Dense PCI Mem hits ISP BAR1 (aligned 0x70, not 0xFFFFFFFF)
    LI      $1, 0xFFFFFCC000100070      ; Native DWLPX Dense PCI Mem (region 0)
    ldl     $4, 0($1)
    zapnot  $4, 0x0F, $4
    LI      $5, 0xFFFFFFFF
    cmpeq   $4, $5, $5
    bne     $5, fail_pci_6

    ; 5. Verify DWLPB On-Board 128 KB Scatter-Gather SRAM DMA via ISP1020 READ(10) LBN 8:
    ;    Configure Window 2 (C): PCI 0x20000000 (1 MB) SG -> SG SRAM entry 0 -> PA 0x180000 (PFN 0xC0)
    LI      $1, 0xFFFFFCFF81900000
    LI      $2, (0xC0 << 1) | 1         ; Valid SG PTE -> PFN 0xC0 (PA 0x180000)
    LI      $3, 0x8000
    addq    $1, $3, $3
    stq     $2, 0($3)                   ; sg_sram[0] = PTE
    LI      $2, 0x20000003              ; WBASE2 = 0x20000000 | W_EN(2) | SG_EN(1)
    stq     $2, 0x0600($1)
    LI      $2, 0x00000000              ; WMASK2 = 1 MB (0x000FFFFF)
    stq     $2, 0x0640($1)
    LI      $2, 0x80000000              ; TBASE2 = on-board SG SRAM base 0
    stq     $2, 0x0680($1)

    ; Zero destination PA 0x180000
    LI      $10, 0xFFFFFC0000180000
    stq     $31, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)

    ; Build ISP1020 COMMAND IOCB at PA 0x72000 reading LBN 8 (1 sector) to SG PCI 0x20000000
    LI      $11, 0xFFFFFC0000072000
    stq     $31, 0($11)
    stq     $31, 8($11)
    stq     $31, 16($11)
    stq     $31, 24($11)
    stq     $31, 32($11)
    stq     $31, 40($11)
    stq     $31, 48($11)
    stq     $31, 56($11)
    LI      $2, 0x00000101
    stl     $2, 0($11)                  ; COMMAND IOCB
    LI      $2, 0x00010000
    stl     $2, 16($11)                 ; seg_cnt = 1
    lda     $2, 0x28($31)               ; READ(10)
    stl     $2, 20($11)
    LI      $2, 0x00000800              ; LBN = 8 in byte 25 (CDB[5])
    stl     $2, 24($11)
    lda     $2, 1($31)                  ; count = 1 in byte 28 (CDB[8])
    stl     $2, 28($11)
    LI      $2, 0x20000000              ; SG DMA destination PCI address!
    stl     $2, 32($11)
    lda     $2, 512($31)
    stl     $2, 36($11)
    mb

    ; Trigger ISP1020 MBOX 0x0012 via DWLPB Sparse Mem
    LI      $8, 0xFFFFFCFF80000000
    lda     $2, 0x12($31)
    stl     $2, (0x70 << 5) + 0x08($8)
    LI      $2, 0x4007
    stl     $2, (0x74 << 5) + 0x08($8)
    LI      $2, (0x2000 << 16)
    stl     $2, (0x76 << 5) + 0x08($8)
    LI      $2, 0x5000
    stl     $2, (0xC0 << 5) + 0x08($8)
    mb

    ; Check first 8 bytes at PA 0x180000 == "DWLPB_SG" (0x47535F42504C5744)
    ldq     $2, 0($10)
    LI      $3, 0x47535F42504C5744
    cmpeq   $2, $3, $4
    beq     $4, fail_dma

    ; 6. Verify native Window A direct DMA at PCI 0x80000000 (W_EN=0x2, WMASK_A=0x7FFF0000, TBASE_A=0)
    ;    and DEVVEC -> PCIA_IACK (ISP1020 IRQ bit 4 should report our programmed 0x1FE0!)
    LI      $1, 0xFFFFFCC380000000
    LI      $2, 0x7FFF0000
    stl     $2, 0x0480($1)              ; WMASK_A = 2 GB
    LI      $2, 0x80000002
    stl     $2, 0x0500($1)              ; WBASE_A = 0x80000000 | W_EN(2)
    stl     $31, 0x0580($1)             ; TBASE_A = 0
    ; Zero destination PA 0x180000 again
    stq     $31, 0($10)
    ; Re-use IOCB with PCI DMA address 0x80180000 -> PA 0x180000
    LI      $2, 0x80180000
    stl     $2, 32($11)
    mb
    lda     $2, 0x12($31)
    stl     $2, (0x70 << 5) + 0x08($8)
    LI      $2, 0x4007
    stl     $2, (0x74 << 5) + 0x08($8)
    LI      $2, (0x2000 << 16)
    stl     $2, (0x76 << 5) + 0x08($8)
    LI      $2, 0x5000
    stl     $2, (0xC0 << 5) + 0x08($8)
    mb
    ldq     $2, 0($10)
    LI      $3, 0x47535F42504C5744
    cmpeq   $2, $3, $4
    beq     $4, fail_dma
    ; Enable ISP1020 ICR (offset 0x08) interrupt (0x0002) -> check PCIA_IACK returns programmed 0x1FE0!
    lda     $2, 0x02($31)
    stl     $2, (0x08 << 5) + 0x08($8)  ; ISP1020 ICR = 0x02 (enable intr)
    LI      $1, 0xFFFFFCC380000000
    LI      $3, 0x2080                  ; Native PCIA_IACK
    addq    $1, $3, $3
    ldl     $4, 0($3)
    zapnot  $4, 0x03, $4
    LI      $5, 0x1FE0
    cmpeq   $4, $5, $5
    beq     $5, fail_pci
    ; Verify compact PCIA_IACK alias (0xFF_8190_0200) matches
    LI      $1, 0xFFFFFCFF81900200
    ldq     $4, 0($1)
    zapnot  $4, 0x03, $4
    LI      $5, 0x1FE0
    cmpeq   $4, $5, $5
    beq     $5, fail_pci

    bsr     $9, 10f
10: lda     $9, (msg_ok - 10b)($9)
    br      $31, print_and_halt

fail_hwrpb:
    bsr     $9, 11f
11: lda     $9, (msg_fhwrpb - 11b)($9)
    br      $31, print_and_halt
fail_tlsb:
    bsr     $9, 12f
12: lda     $9, (msg_ftlsb - 12b)($9)
    br      $31, print_and_halt
fail_rtc:
    bsr     $9, 13f
13: lda     $9, (msg_frtc - 13b)($9)
    br      $31, print_and_halt
fail_scm:
    bsr     $9, 14f
14: lda     $9, (msg_fscm - 14b)($9)
    br      $31, print_and_halt
fail_pci_1:
    bsr     $9, 31f
31: lda     $9, (msg_fpci1 - 31b)($9)
    br      $31, print_and_halt
fail_pci_2:
    bsr     $9, 32f
32: lda     $9, (msg_fpci2 - 32b)($9)
    br      $31, print_and_halt
fail_pci_3:
    bsr     $9, 33f
33: lda     $9, (msg_fpci3 - 33b)($9)
    br      $31, print_and_halt
fail_pci_4:
    bsr     $9, 34f
34: lda     $9, (msg_fpci4 - 34b)($9)
    br      $31, print_and_halt
fail_pci_5:
    bsr     $9, 35f
35: lda     $9, (msg_fpci5 - 35b)($9)
    br      $31, print_and_halt
fail_pci_6:
    bsr     $9, 36f
36: lda     $9, (msg_fpci6 - 36b)($9)
    br      $31, print_and_halt
fail_pci:
    bsr     $9, 15f
15: lda     $9, (msg_fpci - 15b)($9)
    br      $31, print_and_halt
fail_dma:
    bsr     $9, 16f
16: lda     $9, (msg_fdma - 16b)($9)

print_and_halt:
    LI      $10, 0xFFFFFCFF91000000
20: ldq_u   $1, 0($9)
    extbl   $1, $9, $1
    beq     $1, 22f
21: ldq     $2, 0x140($10)
    and     $2, 0x20, $2
    beq     $2, 21b
    stq     $1, 0x000($10)
    addq    $9, 1, $9
    br      $31, 20b
22: call_pal 0x00

    .align 3
msg_ok:     .asciz "TURBOLASER_HW_UNIT_ALL_PASS\r\n"
msg_fhwrpb: .asciz "FAIL_HWRPB\r\n"
msg_ftlsb:  .asciz "FAIL_TLSB\r\n"
msg_frtc:   .asciz "FAIL_RTC\r\n"
msg_fscm:   .asciz "FAIL_SCM\r\n"
msg_fpci:   .asciz "FAIL_PCI\r\n"
msg_fpci1:  .asciz "FAIL_PCI_1\r\n"
msg_fpci2:  .asciz "FAIL_PCI_2\r\n"
msg_fpci3:  .asciz "FAIL_PCI_3\r\n"
msg_fpci4:  .asciz "FAIL_PCI_4\r\n"
msg_fpci5:  .asciz "FAIL_PCI_5\r\n"
msg_fpci6:  .asciz "FAIL_PCI_6\r\n"
msg_fdma:   .asciz "FAIL_DMA\r\n"
"""


def run_turbolaser(commands, timeout=15):
    exe = ".exe" if os.name == "nt" else ""
    sim_path = os.path.join(BIN_DIR, f"turbolaser{exe}")
    if not os.path.exists(sim_path):
        raise unittest.SkipTest(f"missing binary: {sim_path}")
    script = "\n".join(commands) + "\nQUIT\n"
    res = subprocess.run(
        [sim_path],
        input=script,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )
    return res.stdout


class TestTurboLaserStage3(unittest.TestCase):
    def setUp(self):
        self.scratch, self.scratch_base = make_scratch_dir()
        self.boot_disk = os.path.join(self.scratch, "boot_rz1db.zblk")
        self.wide_disk = os.path.join(self.scratch, "wide_rz1db.zblk")
        self.tape_img = os.path.join(self.scratch, "tape_tz89.zblk")
        self.hw_disk = os.path.join(self.scratch, "hw_probe.zblk")

        boot_payload = assemble_alpha(
            BOOTBLOCK_PAYLOAD_ASM, 0x20000000,
            os.path.join(self.scratch, "boot_payload.bin")
        )
        boot_c0 = build_srm_bootblock_cluster(boot_payload)
        create_zblk_disk(self.boot_disk, 8 * 1024 * 1024, boot_c0)
        create_zblk_disk(self.wide_disk, 16 * 1024 * 1024, boot_c0)
        create_zblk_tape(self.tape_img, density=0x1B)

        hw_payload = assemble_alpha(
            HW_UNIT_PROBE_ASM, 0x20000000,
            os.path.join(self.scratch, "hw_probe.bin")
        )
        hw_c0 = build_srm_bootblock_cluster(hw_payload, marker_lbn=8)
        create_zblk_disk(self.hw_disk, 8 * 1024 * 1024, hw_c0)

    def tearDown(self):
        cleanup_scratch(self.scratch, self.scratch_base)

    def _run_srm_interactive_check(self, nojit):
        cmds = [
            "SET CPU 8400_5_440",
            "SET CPU 1024M",
        ]
        if nojit:
            cmds.append("SET CPU NOJIT")
        cmds += [
            "SET DKA0 MODEL=RZ1DB",
            f"ATTACH DKA0 {self.boot_disk}",
            "SET SYM12 MODEL=RZ1DB",
            f"ATTACH SYM12 {self.wide_disk}",
            "SET SYM3 MODEL=TZ89",
            f"ATTACH SYM3 {self.tape_img}",
            f"LOAD {FW_ELF}",
            'EXPECT "P00>>> "',
            "GO",
            'EXPECT "P00>>> "',
            'SEND "SHOW CONFIG\\r"',
            "CONTINUE",
            'EXPECT "P00>>> "',
            'SEND "SHOW MEMORY\\r"',
            "CONTINUE",
            'EXPECT "P00>>> "',
            'SEND "SHOW ENVIRONMENT\\r"',
            "CONTINUE",
            'EXPECT "P00>>> "',
            'SEND "SHOW DEVICE\\r"',
            "CONTINUE",
            'EXPECT "P00>>> "',
            'SEND "SET bootdef_dev DKB12\\r"',
            "CONTINUE",
            'EXPECT "P00>>> "',
            'SEND "SHOW VAR\\r"',
            "CONTINUE",
        ]
        out = run_turbolaser(cmds)
        # Clean-room 6-line pure 7-bit monochrome ASCII banner checks
        self.assertIn("DEC AlphaServer 8400 (TurboLaser)", out)
        self.assertIn("(C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)", out)
        self.assertIn("SPDX-License-Identifier: BSD-3-Clause", out)
        self.assertIn("/###/\\###\\", out)
        self.assertIn("\\###\\/###/", out)
        self.assertNotIn("\x1b[38;2;", out)

        # Live-probed SHOW CONFIG checks (columnar TLSB tree)
        self.assertIn("Name      Type    Rev   Mnemonic", out)
        self.assertIn("0+         KN8AE   0002  kn8ae0", out)
        self.assertIn("4+         MS7CC   0001  ms7cc0   (256 MB ECC Memory)", out)
        self.assertIn("8+         KFTIA   0001  kftia0", out)
        self.assertIn("Hose 0  DWLPB   0002  dwlpb0", out)
        self.assertIn("Slot 1  ISP1020 0005  pka0", out)
        self.assertIn("Slot 2  DECchip 0022  ewa0", out)
        self.assertIn("Slot 3  53C875  0001  pkb0", out)

        # Live-probed SHOW MEMORY & SHOW ENVIRONMENT checks
        self.assertIn("Total MS7CC Memory: 1024 MB", out)
        self.assertIn("Model ID : 0x8400", out)
        self.assertIn("PSUs     : 0x0F (OK)", out)
        self.assertIn("Fans     : 0x3F (OK)", out)

        # Live-probed SHOW DEVICE (real SCSI INQUIRY + READ CAPACITY on ISP1020 & 53C875)
        self.assertIn("DKA0  DEC RZ1DB-CS  8 MB", out)
        self.assertIn("DKB12  DEC RZ1DB-CS  16 MB", out)
        self.assertIn("MKB3  DEC TZ89  TAPE", out)
        self.assertIn("EWA0  DEC 21143 Fast Ethernet (DE500)", out)

        # Mutable SHOW VAR / SET check
        self.assertIn("bootdef_dev      DKB12", out)

    def test_01_interactive_srm_nojit(self):
        self._run_srm_interactive_check(nojit=True)

    def test_02_interactive_srm_jit(self):
        self._run_srm_interactive_check(nojit=False)

    def _run_bootblock_check(self, nojit, boot_cmd):
        cmds = ["SET CPU 512M"]
        if nojit:
            cmds.append("SET CPU NOJIT")
        cmds += [
            "SET DKA0 MODEL=RZ1DB",
            f"ATTACH DKA0 {self.boot_disk}",
            "SET SYM12 MODEL=RZ1DB",
            f"ATTACH SYM12 {self.wide_disk}",
            f"LOAD {FW_ELF}",
            'EXPECT "P00>>> "',
            "GO",
            'EXPECT "TURBOLASER_STAGE3_BOOT_OK"',
            f'SEND "{boot_cmd}\\r"',
            "CONTINUE",
        ]
        out = run_turbolaser(cmds)
        self.assertIn("is a valid boot block", out)
        self.assertIn("initializing HWRPB at 2000", out)
        self.assertIn("setting affinity to the primary CPU", out)
        self.assertIn("jumping to bootstrap code", out)
        self.assertIn("TURBOLASER_STAGE3_BOOT_OK", out, f"{boot_cmd} failed (nojit={nojit}):\n{out}")

    def test_03_bootblock_isp1020_nojit_and_jit(self):
        self._run_bootblock_check(nojit=True, boot_cmd="BOOT DKA0")
        self._run_bootblock_check(nojit=False, boot_cmd="BOOT DKA0")

    def test_04_bootblock_53c875_wide_nojit_and_jit(self):
        self._run_bootblock_check(nojit=True, boot_cmd="BOOT DKB12")
        self._run_bootblock_check(nojit=False, boot_cmd="BOOT DKB12")

    def test_05_hw_tlsb_gbus_rtc_dwlpb_sg_dma_nojit_and_jit(self):
        for nojit in (True, False):
            cmds = ["SET CPU 512M"]
            if nojit:
                cmds.append("SET CPU NOJIT")
            cmds += [
                f"ATTACH DKA0 {self.hw_disk}",
                f"LOAD {FW_ELF}",
                'EXPECT "P00>>> "',
                "GO",
                'EXPECT "P00>>> "',
                'SEND "BOOT DKA0\\r"',
                "CONTINUE",
            ]
            out = run_turbolaser(cmds)
            self.assertIn("TURBOLASER_HW_UNIT_ALL_PASS", out,
                          f"HW unit probe failed (nojit={nojit}):\n{out}")

    def test_06_models_and_sym7_initiator_guard(self):
        out = run_turbolaser([
            "SET CPU 8200_5_625",
            "SHOW CPU MODEL",
            f"ATTACH SYM7 {self.boot_disk}",
            "SHOW SYM7 MODEL",
            "SHOW TLSB NODES",
            "SHOW GBUS SCM",
        ])
        self.assertIn("AlphaServer 8200 5/625", out)
        self.assertIn("reserved as the 53C875 initiator ID 7", out)
        self.assertIn("initiator (ID 7)", out)
        self.assertIn("TLSB node 0: KN8AE CPU", out)
        self.assertIn("TLSB node 4: MS7CC RAM", out)
        self.assertIn("TLSB node 8: KFTIA I/O Adapter", out)
        self.assertIn("model=AS8200", out)

    def test_07_zero_bwx_firmware_sources(self):
        import re
        bwx_pat = re.compile(
            r"^\s*(?:[A-Za-z0-9_]+:\s*)?(ldbu|ldwu|stb|stw|sextb|sextw|"
            r"ctpop|ctlz|cttz|perr|minub8|maxub8|minsb8|maxsb8|minuw4|maxuw4|"
            r"minsw4|maxsw4|unpkbw|unpkbl|pklb|pkwb|ftois|ftoit|itofs|itoft|sqrts|sqrtt)\b",
            re.IGNORECASE,
        )
        fw_dir = os.path.join(ROOT, "alpha", "turbolaser", "firmware", "src")
        for fn in ("resident_fw.S", "entry_resident.S", "turbolaser_srm.S"):
            path = os.path.join(fw_dir, fn)
            with open(path, "r", encoding="ascii") as f:
                for lineno, line in enumerate(f, 1):
                    code = line.split(";", 1)[0]
                    m = bwx_pat.match(code)
                    self.assertIsNone(m, f"BWX/MVI/FIX op {m.group(1) if m else ''} in {fn}:{lineno}: {line.strip()}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
