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

- **`[SYM53C875]`** — Symbios Logic *SYM53C875 PCI-SCSI I/O Processor Data Manual* (Ch. 4 SCRIPTS instruction set, Ch. 5 register set & interrupt masking, on-chip 4 KiB SCRIPTS RAM). Used by `alpha/simh_hba_53c8xx.{h,c}` and `alpha/clipper/clipper_sym.c`.
