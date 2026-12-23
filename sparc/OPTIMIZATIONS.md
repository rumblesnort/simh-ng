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
| **ARM64 Basic-Block JIT (Physical-Page-Keyed, CWP-Independent, Inline `SAVE`/`RESTORE`, Chained)** | `sparc/sparc_jit.h`, `sparc/sparc_jit.c`, `sparc/sparc_mmu.c`, `sparc/sparc_cpu.c` | `SPARC_HAS_ARM64_JIT` | 32 MB `MAP_JIT` arena + 32K 2-way `jit_cache` (`16K × 2`) + `pthread_jit_write_protect_np` + `sys_icache_invalidate`; alias-safe `utlb_write` SMC exclusion; CWP-independent `x27`/`x28` lazy window pointers + inline non-trapping `SAVE`/`RESTORE` + bounded MRU block chaining (`<=1024` insns) | 32 MB dual RW/RX `memfd_create` alias (`SPARC_JIT_USE_MEMFD=1`, runtime `mprotect` fallback) + same cache/chaining/window features + `__builtin___clear_cache` | Compiled out (`typedef int sparc_jit_unused_tu_t;`) | Compiled out |
| **VIS / `ASI_BLK_*` 64-Byte Block Fast Helpers** | `sparc/sparc_mmu.c` (`sparc_asi_blk_load`, `sparc_asi_blk_store`), `sparc/sparc_cpu.c` | `SPARC_HOST_ARM64 && SPARC_HOST_LITTLE_ENDIAN` (NEON) / portable C fallback | Single MMU translation + 4×16-byte NEON `vrev32q_u8` load/store + single `sparc_jit_invalidate_phys(pa, 64)` on store | Same | Portable 16×32-bit `sparc_ram_load_be`/`store_be` loop + single SMC invalidation | Same |
| **Bulk `memcpy` Sabre/CMD646/HME DMA** | `sparc/ultra5/ultra5_io.c` (`ultra5_dma_copy_to_guest`, `ultra5_dma_copy_from_guest`) | Unconditional (Portable C) | Bounds-checked `memcpy` directly into `sparc_mem + pa` with per-chunk `sparc_jit_invalidate_phys` + MMIO byte fallback | Same | Same | Same |

## Wave 1 Solaris 10 uTLB Sizing Benchmark (`mac-arm64`, `sol10_root.dsk` COW clone)

| Configuration | Footprint (I / R / W) | Boot to `console login:` | `compiled` | `invals` | `arena_resets` |
|---|---:|---:|---:|---:|---:|
| Baseline (`c675928f`, shared `utlb_gen`, `256`) | 24 KB | `174.82s` | n/a | n/a | n/a |
| Commit 1A (`256i` / `256d`) | 24 KB | `163.84s` | `1,977,555` | `330` | `327` |
| Commit 1B (`1024i` / `1024d`) | 96 KB | `157.48s` | `1,913,062` | `315` | `313` |
| **Commit 1B (`1024i` / `2048d`, default)** | **160 KB** | **`157.03s`** | **`1,887,333`** | **`311`** | **`308`** |
| Commit 1B (`4096i` / `4096d`) | 384 KB | `156.00s` | `1,922,917` | `316` | `313` |
