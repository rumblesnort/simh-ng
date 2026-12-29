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
| **Split I/D uTLB (`1024i`/`2048d`) + 8 KB `ifetch_page` + 4-Entry 4 MB Superpage Mini-TLB** | `sparc/sparc_defs.h`, `sparc/sparc_mmu.c` (`tlb_lookup`, `sparc_utlb_invalidate_i`/`_d`, `utlb_evict_va_i`/`_d`) | `SPARC_FAST_TLB` | O(1) `(va >> 13) & mask` split uTLB (160 KB total, incl. `ASI_S` caching), 4-entry 4 MB superpage index checked before the 64-entry TLB linear walk (rebuilt coherently on demap/replace), 0 flush on empty TTE inserts, targeted 8 KB eviction | Same | Same | Architectural 64-entry iTLB/dTLB |
| **Big-Endian `memcpy` + `bswap` RAM Fast Path** | `sparc/sparc_defs.h` (`sparc_ram_load_be`, `sparc_ram_store_be`), `sparc/sparc_mmu.c`, `sparc/ultra5/ultra5_io.c` | `SPARC_HOST_LITTLE_ENDIAN && SPARC_HAS_BIT_BUILTINS` | Inlined `memcpy` + `__builtin_bswap16/32/64` | Same | Same | Portable byte-shift loop |
| **Dirty-Flag Interrupt Evaluation (Hoisted onto `SPARC_CPU`)** | `sparc/sparc_defs.h`, `sparc/sparc_cpu.c` (`sim_instr`), `sparc/sparc_jit.c`, `sparc/sparc_mmu.c`, `sparc/ultra5/ultra5_io.c` | Unconditional (Portable C) | `sparc_cpu.irq_dirty` lives directly in `SPARC_CPU` (1-insn `ldr w13, [x19, #off]` in JIT exits, zero literal-pool loads); evaluates `sparc_check_irqs()` / `SOFTINT` only when set | Same | Same | Same |
| **Hardware `POPC`** | `sparc/sparc_cpu.c` | `SPARC_HAS_BIT_BUILTINS` | `__builtin_popcountll` | Same | Same | Bit-counting loop |
| **ARM64 Basic-Block JIT (`PSTATE_AM=1` 32-bit, 131K 4-Way Cache, Direct `B` Patching, O(blocks_on_page) SMC, Dead-CCR Elision, Expanded ISA)** | `sparc/sparc_jit.h`, `sparc/sparc_jit.c`, `sparc/sparc_mmu.c`, `sparc/sparc_cpu.c` | `SPARC_HAS_ARM64_JIT` | 128 MB `MAP_JIT` virtual arena + 131K 4-way `jit_cache` (`32K × 4`) with hit-decay admission filter (`HOT_THRESH=8`, `MAX_INSNS=64`, `max_budget=16384`) + packed 64-bit `tag` (`(gen<<32)\|(win<<16)\|mode_key`, packing `gbank`/`PSTATE_AM`/`PSTATE_PEF` and deduplicating `primary_ctx`) + O(blocks_on_page) intrusive per-page SMC invalidation + same-page dual-edge direct `B` forward/backpatching (guarded by `tag`/`vpage`/`ppage`) + shared ARM64 4-way cache-lookup trampoline with direct `utlb_ifetch[uidx]` cross-page probe + backward dead-CCR liveness & non-serializing logic CCR + `*cc → BPcc/Bicc` direct ARM64 `NZCV` fusion + CWP-independent `x27`/`x28` + inline `SAVE`/`RESTORE`, `JMPL`/`ret`/`retl`, annulled `BPcc`/`Bicc`/`BPr`, delay-slot mem ops & `SAVE`/`RESTORE`, `LDD`/`STD`, `CASA`/`CASXA`, `LDDF`/`STDF`/`LDF`/`STF`, scalar FP (`FMOVs/d`, `FNEGs/d`, `FABSs/d`, `FADDs/d`, `FSUBs/d`, `FMULs/d`, `FDIVs/d`, `FSQRTs/d`, `FCMPs/d`, `FMOVcc`), `RD %y/%ccr/%asi/%tick/%pc/%fprs`, `MEMBAR`, `ASI_N`/`ASI_S`, `MOVcc`, `ADDC`/`SUBC`, `UDIVX`/`SDIVX` + bail-stub coalescing | 128 MB dual RW/RX `memfd_create` alias (`SPARC_JIT_USE_MEMFD=1`, consistent 16 KB `mprotect` fallback) + same cache/chaining/ISA features + `__builtin___clear_cache` | Compiled out (`typedef int sparc_jit_unused_tu_t;`) | Compiled out |
| **Sabre 64-Entry & SysIO 16-Entry IOMMU Mini-TLB** | `sparc/ultra5/ultra5_io.c` (`ultra5_iommu_translate`, `ultra5_iommu_tlb_flush`) | Unconditional (mutex under `SPARC_HAS_PTHREAD`) | 64-entry direct-mapped IOTLB on Sabre/Hummingbird (`ultra5`/`blade100`/`blade150`) and 16-entry fully-associative FIFO IOTLB matching `[US12]` STP2220 SysIO on `ultra1`/`ultra1e`/`ultra2` (invalidated on `iommu_ctrl`/`tsb_base`/TSB flush writes) | Same | Same | Same |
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

## Wave 7B Speed Sprint A/B Benchmarks (`mac-arm64`, Apple M1 Pro, Disposable APFS Clones)

| Workload | Baseline (`e18cbde0` / Wave 6) | Wave 7B | Speedup | Wave 7B `compiled` / `arena_resets` / Throughput |
|---|---:|---:|---:|---|
| **NetBSD 11.1** (`ultra5`, boot to `login:`) | `62.54s` (`e18cbde0`) | **`24.92s`** | **`2.51×` (`-60.2%`)** | `141,175` compiled · `0` resets · `101.3 MIPS` |
| **FreeBSD 12.4** (`ultra5`, boot to `login:`) | `223.7s` (Wave 6) | **`119.71s`** | **`1.87×` (`-46.5%`)** | `198,540` compiled · `0` resets · `288.3 MIPS` |
| **Debian 13** (`ultra5`, full boot to `login:`) | `145.5s` (Wave 6) | **`91.12s`** | **`1.60×` (`-37.4%`)** | `831,158` compiled · `3` resets · `161.9 MIPS` (`cksum 16 MB: 3.73s`) |
| **OpenBSD 8.0** (`ultra5`, boot to `login:`) | `250.4s` (Wave 6) | **`157.76s`** | **`1.59×` (`-37.0%`)** | `865,800` compiled · `4` resets · `154.3 MIPS` |
| **Solaris 9** (`ultra5`, boot to `console login:`) | `42.0s` (Wave 6) | **`28.29s`** | **`1.48×` (`-32.6%`)** | `146,858` compiled · `0` resets · `78.8 MIPS` |
| **Solaris 10 U8** (`ultra5`, boot to `console login:`) | `138.81s` (`e18cbde0`) | **`108.46s`** | **`1.28×` (`-21.9%`)** | `537,555` compiled · `2` resets (`6.27B` insns) |
| **Solaris 10 U8 32-bit `cksum 16 MB`** (`PSTATE_AM=1`) | `16.40s` (`e18cbde0`) | **`4.90s`** | **`3.35×` (`-70.1%`)** | 32-bit SPARC V8plus userland fully JIT-compiled |
| **Solaris 8** (`ultra5`, boot to `console login:`) | — | **`100.34s`** | — | `109,406` compiled · `0` resets · `90.5 MIPS` |
| **OpenBSD 8.0 ISO** (`ultra1`, ESP + 16-entry SysIO IOTLB) | `14.2s` (Wave 6) | **`10.13s`** | **`1.40×` (`-28.7%`)** | Restored 16-entry fully-associative FIFO SysIO IOTLB |
