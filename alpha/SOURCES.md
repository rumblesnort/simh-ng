<!-- Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng) -->
<!-- SPDX-License-Identifier: BSD-3-Clause -->

# Alpha Branch Standards & Reference Sources

## Storage, Compression & Peripheral Identity (`FB-028` / `FB-030` / `FB-037`)

- **`[RFC1950]`** — Deutsch, P., and J.-L. Gailly, *ZLIB Compressed Data Format Specification version 3.3*, IETF RFC 1950 (May 1996). Used by `alpha/simh_zblk.{h,c}` for `SMHZBLK1` `algo_id = 1` (`Z_BEST_SPEED`).
- **`[RFC1951]`** — Deutsch, P., *DEFLATE Compressed Data Format Specification version 1.3*, IETF RFC 1951 (May 1996). Underlying lossless compression format for `SIMH-ZBLK` disk clusters and framed tape records.
- **`[SSC-2]`** — INCITS 380-2003, *SCSI Stream Commands - 2 (SSC-2)*. Reference for sequential-access tape `FILEMARK`, `EOM`, `REWIND`, and `SPACE` semantics in `alpha/simh_zblk.{h,c}` and `alpha/alpha_periph.c`.
- **`PERIPHERAL_IDENTITY_CATALOG.md`** — `simh-ng` §2.1 DEC Alpha storage identity presets (`RZ25L`, `RZ26L`, `RZ28M`, `RZ29B`, `RZ1DB`, `RZ1FB`, `BD036`, `RRD46`, `TLZ06`, `TZ88`). Clean space-padded ASCII `INQUIRY` strings without copyright markers, synthetic `SNG-` serial numbers, and functional equivalence across presets.
- **`MENUCONFIG_DIST_SPEC.md`** — §3.6 `SIMH-ZBLK` v1 Layer 1 container format (`SMHZBLK1`, 64 KiB sparse random-access clusters, `ZBLK_FLAG_RAW` fallback, crash-safe Copy-on-Write metadata flush ordering).

## PCI UltraSCSI HBA (`FB-025` / `FB-028`)

- **`[SYM53C875]`** — Symbios Logic *SYM53C875 PCI-SCSI I/O Processor Data Manual* (Ch. 4 SCRIPTS instruction set, Ch. 5 register set & interrupt masking, on-chip 4 KiB SCRIPTS RAM). Used by `alpha/simh_hba_53c8xx.{h,c}`, `alpha/clipper/clipper_sym.c`, and `alpha/turbolaser/turbolaser_dwlpb.c`.

## DEC AlphaServer 8200 / 8400 *TurboLaser* (`FB-040` / `FB-007`)

- **`[TL-TM]`** — Digital Equipment Corporation, *AlphaServer 8200/8400 System Technical Manual* (`EK-T8030-TM`). Reference for the 9-slot 256-bit coherent TLSB backplane (`0xFF_8800_0000 + (node << 22)`), 40-bit physical address map (`0xFF_8000_0000`–`0xFF_9FFF_FFFF`), `KN8AE` CPU modules, `MS7CC` ECC DRAM modules, `KFTIA`/`KFTHA` I/O adapters, and `SCM`/`OCP` chassis telemetry in `alpha/turbolaser/`.
- **`[KN8AE-TM]`** — Digital Equipment Corporation, *KN8AE CPU Module Technical Reference* (`EK-KN8AE-TM`). Reference for EV5/EV56 TLSB CSR offsets (`TLDEV`, `TLBER`, `TLVID`, `TLESR0..3`, `TLILID0..3`, `TLCPUMASK`, `TLINTMASK0..3`, `TLINTRSUM`, `TLCPUID`) and `GBUS` (`0xFF_9000_0000`) 64-byte-strided `ttya`/`ttyb` console UARTs, `MC146818` TOY/RTC clock, Flash ROM, and `WHAMI`/`MISC` registers.
- **`[DWLPB-TM]`** — Digital Equipment Corporation, *DWLPA / DWLPB PCI Bus Adapter Technical Manual* (`EK-DWLPB-TM`). Reference for the Alpha Sparse/Dense PCI Byte-Enable Contract, `HPC` CSRs (`PCIA_PRESENT`, `PCIA_CTL`, `PCIA_ERR`, `PCIA_IMASK`, `PCIA_IRR`, `PCIA_EOI`, `PCIA_HAE_MEM`), `WBASE0..3`/`WMASK0..3`/`TBASE0..3` direct & scatter-gather DMA windows, and on-board 128 KiB scatter-gather page-table SRAM.
- **`[NETBSD-ALPHA]`** — NetBSD/alpha BSD-licensed platform headers (`arch/alpha/tlsb/{tlsbreg.h,gbusreg.h}`, `arch/alpha/pci/dwlpxreg.h`, `arch/alpha/tlsb/mcclock_tlsb.c`, `arch/alpha/alpha/dec_kn8ae.c`), used strictly as a factual cross-reference for `ST_DEC_21000` (`22`) `HWRPB`, `TLDEV_DTYPE_*`, `GBUS` clock stride, and `DWLPB` register semantics (zero code copied).
