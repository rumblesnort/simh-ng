# SPARC (`sun4u` / Ultra 5) Performance Optimizations

This document catalogs every CPU, MMU, TLB, I/O, and architecture-aware optimization in `sparc/`, its compile-time guard, and its behavior across all supported host targets.

## Host Capability Guards (`sparc/sparc_caps.h`)

| Macro | Meaning | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|
| `SPARC_OS_APPLE` / `SPARC_OS_LINUX` | Host OS detection | `1` / `0` | `0` / `1` | `0` / `1` | `0` / `0` |
| `SPARC_HOST_ARM64` / `SPARC_HOST_X86_64` | Host ISA detection | `1` / `0` | `1` / `0` | `0` / `1` | `0` / `0` |
| `SPARC_HOST_LITTLE_ENDIAN` | Little-endian host RAM layout | `1` | `1` | `1` | `0` (or `1` if LE) |
| `SPARC_HAS_BIT_BUILTINS` | GCC/Clang `__builtin_bswap*` / `__builtin_popcountll` | `1` | `1` | `1` | `0` |
| `SPARC_FAST_TLB` | Split I/D direct-mapped uTLB (`1024i` / `2048d`) + 8 KB `ifetch_page` | `1` (default) | `1` (default) | `1` (default) | `0` (architectural TLB) |
| `SPARC_HAS_ARM64_JIT` | `SPARC_JIT_ENABLE && SPARC_HOST_ARM64 && (APPLE \|\| LINUX)` | `1` (default) / `0` | `1` (default) / `0` | `0` (forced) | `0` (forced) |
| `SPARC_JIT_USE_MEMFD` | Dual RW/RX `memfd_create` W^X alias mapping (0 per-block `mprotect`) | `0` (`MAP_JIT`) | `1` (default) | `0` | `0` |

---

## Optimization Catalog

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **Split I/D uTLB (`1024i`/`2048d`) + 8 KB `ifetch_page`** | `sparc/sparc_defs.h`, `sparc/sparc_mmu.c` (`sparc_utlb_invalidate_i`/`_d`, `utlb_evict_va_i`/`_d`) | `SPARC_FAST_TLB` | O(1) `(va >> 13) & mask` split uTLB (160 KB total), 0 flush on empty TTE inserts, targeted 8 KB eviction | Same | Same | Architectural 64-entry iTLB/dTLB |
| **Big-Endian `memcpy` + `bswap` RAM Fast Path** | `sparc/sparc_defs.h` (`sparc_ram_load_be`, `sparc_ram_store_be`), `sparc/sparc_mmu.c`, `sparc/ultra5/ultra5_io.c` | `SPARC_HOST_LITTLE_ENDIAN && SPARC_HAS_BIT_BUILTINS` | Inlined `memcpy` + `__builtin_bswap16/32/64` | Same | Same | Portable byte-shift loop |
| **Dirty-Flag Interrupt Evaluation** | `sparc/sparc_cpu.c` (`sim_instr`), `sparc/sparc_mmu.c`, `sparc/ultra5/ultra5_io.c` | Unconditional (Portable C) | Evaluates `sparc_check_irqs()` / `SOFTINT` only when `sparc_irq_dirty` is set | Same | Same | Same |
| **Hardware `POPC`** | `sparc/sparc_cpu.c` | `SPARC_HAS_BIT_BUILTINS` | `__builtin_popcountll` | Same | Same | Bit-counting loop |
| **Static 64 KB CMD646 BMDMA Buffer** | `sparc/ultra5/ultra5_io.c` | Unconditional (Portable C) | Transfers a full PRD entry without per-IO `malloc`/`free` | Same | Same | Same |
| **ARM64 Basic-Block JIT (Physical-Page-Keyed, CWP-Independent, Inline `SAVE`/`RESTORE`, Native Chained, NZCV-Fused)** | `sparc/sparc_jit.h`, `sparc/sparc_jit.c`, `sparc/sparc_mmu.c`, `sparc/sparc_cpu.c` | `SPARC_HAS_ARM64_JIT` | 128 MB `MAP_JIT` virtual arena + 64K 2-way `jit_cache` (`32K × 2`) + packed 64-bit `tag` (`(gen<<32)\|(win<<16)\|mode_key`, deduplicating 13-bit `primary_ctx` while keeping live `ctx_key` in `JIT_OFF_CTXWIN` for exact uTLB checks — Debian 13 `login:` `103.59s` @ `141.3 MIPS`, `resets 21→16`; NetBSD 11.1 `compiled -61%`, `resets 7→2`) + `pthread_jit_write_protect_np` + `sys_icache_invalidate`; alias-safe `utlb_write` SMC exclusion; CWP-independent `x27`/`x28` window pointers; shared ARM64 2-way cache-lookup trampoline with direct `utlb_ifetch[uidx]` cross-page probe + compile-time self-loop direct `B` (`<=4096`-insn slice budget, `B imm26` +-128 MB exits); `*cc → BPcc/Bicc` direct ARM64 `NZCV` fusion (exact `cpu->ccr` preserved); inline `SAVE`/`RESTORE`, `JMPL`/`ret`/`retl`, annulled `BPcc`/`Bicc`/`BPr`, delay-slot loads/stores (incl. `CALL` delay mem ops with `npc=target` bailout) & `SAVE`/`RESTORE`, `MOVcc`, `ADDC`/`ADDCcc`/`SUBC`/`SUBCcc`, `UDIVX`/`SDIVX` | 128 MB dual RW/RX `memfd_create` alias (`SPARC_JIT_USE_MEMFD=1`, runtime `mprotect` fallback) + same cache/chaining/fusion features + `__builtin___clear_cache` | Compiled out (`typedef int sparc_jit_unused_tu_t;`) | Compiled out |
| **Sabre IOMMU 64-Entry Direct-Mapped Mini-TLB** | `sparc/ultra5/ultra5_io.c` (`ultra5_iommu_translate`, `ultra5_iommu_tlb_flush`) | Unconditional (mutex under `SPARC_HAS_PTHREAD`) | Caches recent DMA VA→PA translations (invalidated on `iommu_ctrl`/`tsb_base`/TSB flush writes) | Same | Same | Same |
| **VIS / `ASI_BLK_*` 64-Byte Block Fast Helpers** | `sparc/sparc_mmu.c` (`sparc_asi_blk_load`, `sparc_asi_blk_store`), `sparc/sparc_cpu.c` | `SPARC_HOST_ARM64 && SPARC_HOST_LITTLE_ENDIAN` (NEON) / portable C fallback | Single MMU translation + 4×16-byte NEON `vrev32q_u8` load/store + single `sparc_jit_invalidate_phys(pa, 64)` on store | Same | Portable 16×32-bit `sparc_ram_load_be`/`store_be` loop + single SMC invalidation | Same |
| **Bulk `memcpy` Sabre/CMD646/HME DMA** | `sparc/ultra5/ultra5_io.c` (`ultra5_dma_copy_to_guest`, `ultra5_dma_copy_from_guest`) | Unconditional (Portable C) | Bounds-checked `memcpy` directly into `sparc_mem + pa` with per-chunk `sparc_jit_invalidate_phys` + MMIO byte fallback | Same | Same | Same |
| **Per-vCPU `SPARC_JIT_STATE` + Atomic SMC Ring + 128 B Sub-Page Mask** | `sparc/sparc_defs.h`, `sparc/sparc_jit.c`, `sparc/sparc_cpu.c` | `SPARC_HAS_ARM64_JIT` / `SPARC_HAS_PTHREAD` | All JIT state encapsulated in `SPARC_CPU.jit` (`MAP_JIT` / `memfd` per vCPU); shared `__atomic` `jit_code_bitmap[]` + 128-byte-granularity `jit_subpage_bitmap[JIT_BITMAP_PAGES]` (filters mixed code+data 8 KB page false sharing in O(1), fixing NetBSD 11.1 & FreeBSD 12.4 stalls) + lock-free per-vCPU `smc_ring` drained at bounded chain exits | Same | Same (bitmap/ring stubs) | Same |
| **Async CMD646 BMDMA & HME/LANCE RX Worker Threads** | `sparc/ultra5/ultra5_io.c`, `sparc/ultra5/ultra5_hme.c`, `sparc/ultra5/ultra5_sbus.inc` | `SPARC_HAS_PTHREAD` (`SPARC_SYNC_DMA=1` / `SPARC_SYNC_HME=1` fallback) | Dedicated background worker threads offload host `fseek`/`fread`/`fwrite`, bulk `memcpy` DMA, and `eth_read()` across HME and Ultra 1 Am7990 LANCE/LEDMA; atomic SMC invalidation runs before IRQ delivery + `atexit`/`ultra5_*_quiesce()` teardown | Same | Same | Sync fallback |
| **`SET CPU IDLE` + `pthread_cond_timedwait` Parking** | `sparc/sparc_cpu.c`, `sparc/sparc_jit.c`, `sparc/ultra5/ultra5_io.c` | `SPARC_HAS_PTHREAD` (runtime `SET CPU IDLE` / `NOIDLE`) | Pure-poll block tagging + SAB82532 empty-RX streak yield via bounded 1 ms `pthread_cond_timedwait` woken on IRQ/`XCALL`/DMA/UART; never skips `TICK_INT` | Same | Same | No-op yield |
| **SMP `XCALL` (`ASI_INTR_W`, `0x77`) Plumbing** | `sparc/sparc_mmu.c`, `sparc/sparc_cpu.c` (`sparc_xcall_send`) | Unconditional (mutex under `SPARC_HAS_PTHREAD`) | Writes target `intr_data[0..2]` + `intr_rx_reg` under `sparc_intr_lock`, sets atomic `sparc_irq_dirty = 1`, and signals target condvar | Same | Same | Same |
| **100% Pure SPARC v9 OFW ASM Firmware (`O1`–`O8`, Multi-Sector PIO, On-Demand UFS `boot_archive`, Clean-Room DEFLATE)** | `sparc/ultra5/firmware/src/{ultra5_prom,ofw_cif,ofw_blk,ofw_fs,ofw_boot,ofw_devboot,ofw_inflate,ofw_bootfs,ofw_hostfs}.S` | Unconditional (all 6 sun4u boards; zero `hcall 1` / zero C CIF or loaders) | `cif_pc_ref`-relative dispatch (`O1`), 16-byte `cif_svc_table` arity checks (`O2`), filled `retl` delay slots (`O3`), precomputed FNV-1a hashes (`O4`), 8-byte aligned copies (`O5`), hoisted TLB slot (`O6`), 1-insn SRAM PA (`O7`), large-page PROM TLB miss fill (`O8`), 2 KB SRAM sector cache + multi-block PIO (`<=128` ATA / `<=16` ATAPI & ESP blocks), zero-copy on-demand UFS-inode `boot_archive` (`dev_type=2`, avoiding an 83 MB RAM copy on Solaris 10 HDD), 24 MB reserved BootFS arena with instant reclaim on `n_open==0`, and compact canonical-Huffman `[RFC1950]`/`[RFC1951]` DEFLATE (`ofw_inflate.S`) | Same | Same | Same |
| **Init-Cached Device Trace Flags** | `sparc/ultra5/ultra5_io.c`, `ultra5_sbus.inc`, `sparc/sparc_mmu.c` | Unconditional (Portable C) | Caches `SPARC_{ZS,ESP,IDE,SE,SYSIO,LE,TRAP}_TRACE` environment flags at init/reset, eliminating hot-path `getenv()` calls | Same | Same | Same |

## Wave 1 Solaris 10 uTLB Sizing Benchmark (`mac-arm64`, `sol10_root.dsk` COW clone)

| Configuration | Footprint (I / R / W) | Boot to `console login:` | `compiled` | `invals` | `arena_resets` |
|---|---:|---:|---:|---:|---:|
| Baseline (`c675928f`, shared `utlb_gen`, `256`) | 24 KB | `174.82s` | n/a | n/a | n/a |
| Commit 1A (`256i` / `256d`) | 24 KB | `163.84s` | `1,977,555` | `330` | `327` |
| Commit 1B (`1024i` / `1024d`) | 96 KB | `157.48s` | `1,913,062` | `315` | `313` |
| **Commit 1B (`1024i` / `2048d`, default)** | **160 KB** | **`157.03s`** | **`1,887,333`** | **`311`** | **`308`** |
| Commit 1B (`4096i` / `4096d`) | 384 KB | `156.00s` | `1,922,917` | `316` | `313` |
