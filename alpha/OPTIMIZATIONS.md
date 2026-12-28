# Alpha (`dec3000` EV4, `alcor` EV5, `miata` EV56 & `clipper` EV6) Performance Optimizations

This document catalogs every CPU, MMU, TLB, I/O, DMA, storage, framebuffer, and architecture-aware optimization in `alpha/`, its compile-time guard, and its behavior across all supported host targets.

## Host Capability Guards (`alpha/alpha_caps.h`)

| Macro | Meaning | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|
| `ALPHA_OS_APPLE` / `ALPHA_OS_LINUX` | Host OS detection | `1` / `0` | `0` / `1` | `0` / `1` | `0` / `0` |
| `ALPHA_HOST_ARM64` / `ALPHA_HOST_X86_64` | Host ISA detection | `1` / `0` | `1` / `0` | `0` / `1` | `0` / `0` |
| `ALPHA_HOST_LITTLE_ENDIAN` | Little-endian host RAM layout | `1` | `1` | `1` | `0` (or `1` if LE) |
| `ALPHA_HAS_INT128` | `__SIZEOF_INT128__` available | `1` | `1` | `1` | `0` |
| `ALPHA_HAS_BIT_BUILTINS` | GCC/Clang `__builtin_popcountll`/`clzll`/`ctzll` | `1` | `1` | `1` | `0` |
| `ALPHA_HAS_NEON` | ARM64 NEON (`<arm_neon.h>`) | `1` | `1` | `0` | `0` |
| `ALPHA_HAS_ARM64_JIT` | `ALPHA_JIT_ENABLE && ALPHA_HOST_ARM64 && (APPLE \|\| LINUX)` | `1` (default) / `0` | `1` (default) / `0` | `0` (forced) | `0` (forced) |

---

## Optimization Catalog

### 1. I/O, DMA, Storage & Framebuffer

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **8 KB Page-Chunked PCI / SG DMA** | `alpha/miata/miata_io.c`, `alpha/alcor/alcor_io.c`, `alpha/clipper/clipper_io.c` (`cia_dma_rd`, `cia_dma_wr`) | `ALPHA_HOST_LITTLE_ENDIAN` | 1 `cia_dma_trans()` + `memcpy` per 8 KB page; `alpha_ifetch_invalidate_phys()` on writes | Same | Same | 1 `cia_dma_trans()` per 8 KB page + byte-wise `ReadPB`/`WritePB` |
| **Unified Zero-Copy Aligned Disk I/O & Multi-Threaded GZIP** | `alpha/alpha_storage.c` (`alpha_disk_read_bytes`, `alpha_disk_write_bytes`, `alpha_disk_attach`, `alpha_disk_detach`), `alpha/clipper/clipper_io.c`, `alpha/clipper/alpha_sys_defs.h` | `HAVE_ZLIB` / `HAVE_ZLIB_NG`, `ALPHA_HAS_PTHREAD` | Direct 512B-aligned `sim_disk_rdsect`/`wrsect` without `malloc`/`memcpy`; multi-threaded `.gz` | Same | Same | Same aligned fast-path; sequential `.gz` if `!ALPHA_HAS_PTHREAD` |
| **Static 2 MB ISP1020 Transfer Buffer** | `alpha/clipper/clipper_io.c`, `alpha/alcor/alcor_io.c`, `alpha/miata/miata_io.c` (`isp_exec_iocb`) | Unconditional (Portable C) | Static 2 MB buffer for `READ(6/10)` & `WRITE(6/10)` (heap fallback only `>2 MB`) | Same | Same | Same |
| **64 KB CMD646 IDE BMDMA Buffer** | `alpha/alpha_periph.c` (`ide_finish_dma`) | Unconditional (Portable C) | Static 64 KB buffer transfers a full PRD entry in one disk + DMA call | Same | Same | Same |
| **8 KB Page-Chunked SRM `CCB_READ`/`CCB_WRITE`** | `alpha/miata/miata_io.c`, `alpha/alcor/alcor_io.c`, `alpha/clipper/clipper_io.c`, `alpha/dec3000/dec3000_io.c` (`srm_try_ccb`) | `ALPHA_HOST_LITTLE_ENDIAN` | 8 KB page-chunked `memcpy` directly to/from guest RAM + 1 `alpha_ifetch_invalidate_phys()` per page (eliminates per-byte `WritePB`/`ReadPB` loops on SRM boot reads) | Same | Same | Byte-wise `ReadPB`/`WritePB` fallback |
| **DEC 3000 LANCE 16 B GAP16 Bulk DMA** | `alpha/dec3000/dec3000_io.c` (`ln_xmt_pkt`, `ln_rcv_pkt`) | `ALPHA_HOST_LITTLE_ENDIAN` | 16-byte stripe `memcpy` across GAP16 DMA buffer + page-level `alpha_ifetch_invalidate_phys()` on RX | Same | Same | Byte-wise `ReadPB`/`WritePB` |
| **Precomputed Host RGB LUTs, `vga_any_dirty` & TGA Loop Hoist** | `alpha/alpha_periph.c` (`vga_svc`, `vga_wr`, `tga_write_px_raw`, `tga_mark_span_dirty`) | `USE_SIM_VIDEO` | Cached RGB LUTs rebuilt only on `vga_cmap_dirty`; `vga_any_dirty` fast-exit skips clean 60 Hz scan sweeps; CRTC cursor writes (`0x0A/0x0B/0x0E/0x0F`) dirty only old+new text cursor rows without rebuilding LUTs; `stride`/`vb` hoisted out of TGA inner loops | Same | Same | Same |

### 2. CPU, MMU & TLB Fast Paths

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **`static inline` Physical RAM Fast Paths** | `alpha/alpha_defs.h` (`ReadPB`..`WritePQ`), `alpha/alpha_mmu.c` | `ALPHA_HOST_LITTLE_ENDIAN` | Inlined RAM `memcpy`/`M[pa>>3]`; MMIO sets `alpha_irq_dirty = 1` | Same | Same | Inlined shift/mask `M[pa>>3]`; MMIO sets `alpha_irq_dirty = 1` |
| **1024-Entry Split I/D Direct-Mapped `utlb` + 8 KB `ifetch_page` (Preserved Across PAL)** | `alpha/alpha_defs.h`, `alpha/alpha_mmu.c`, `alpha/alpha_ev5_tlb.c`, `alpha/alpha_ev6_tlb.c`, `alpha/alpha_ev5_pal.c`, `alpha/alpha_ev6_pal.c` (`ReadI`, `ReadI_slow`, `ReadB..WriteQ`, `alpha_utlb_flush_i/d`, `alpha_utlb_inval_i/d_va`) | Unconditional (Portable C; `ALPHA_UTLB_SIZE` overridable `256..4096`) | O(1) `(va >> 13) & 0x3FF` uTLB (`96 KB` I/R/W, L1d-resident on Apple Silicon); split `alpha_utlb_igen`/`alpha_utlb_dgen`; `(asn, cm)` + `PTE_ASM`/`KSEG` tagging in `ALPHA_UTLB_ENTRY.pad` (no uTLB flushes on `set_asn`, `set_cm`, or PAL entry/exit—only `alpha_ifetch_page.valid = 0` cleared on PAL transitions); canonical 43-bit `alpha_vpn_to_va()` sign-extension; non-evicting empty-slot fills; GH-aware targeted invalidation (`GH=0..2`, gen-bump fallback at `GH=3`) | Same | Same | Same |
| **Remove `qsort()` from Architectural TLB** | `alpha/alpha_ev5_tlb.c`, `alpha/alpha_ev6_tlb.c` | Unconditional (Portable C) | Linear scan only on `utlb` + `mini_tlb` misses; preserves NLU & `SHOW CPU ITLB/DTLB` | Same | Same | Same |
| **Dirty-Flag & PAL-Gated Interrupt Evaluation** | `alpha/alpha_cpu.c` (`sim_instr`), `dec3000_io.c`, `alcor_io.c`, `miata_io.c`, `clipper_io.c`, `alpha_ev6_pal.c` | Unconditional (Portable C) | Evaluates `pal_eval_intr(1)` only when `!pal_mode && alpha_irq_dirty` (skipped on `OP_PAL19..1F` / `OP_PAL` / traps while in PAL mode) | Same | Same | Same |
| **16-Repeat Gated `idle_snap_r`** | `alpha/alpha_cpu.c` (`sim_instr`) | Unconditional (Portable C) | Avoids 248-byte `memcpy`/`memcmp` until 16 consecutive backward-branch repeats | Same | Same | Same |

### 3. Architecture-Aware Intrinsics & Optional JIT

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **128-bit Multiply & Division (`uemul64`, `ufdiv64`)** | `alpha/alpha_cpu.c` (`uemul64`, `ufdiv64`) | `ALPHA_HAS_INT128` | Native `unsigned __int128` (`MUL`/`UMULH` and single-step FP mantissa division) | Same | Native `unsigned __int128` (`MULQ`/`DIVQ`) | 32-bit split multiply & 57-iter shift-subtract |
| **Bit Builtins (`CTPOP`, `CTLZ`, `CTTZ`, `ieee_norm`, `vax_norm`)** | `alpha/alpha_cpu.c`, `alpha/alpha_fpi.c`, `alpha/alpha_fpv.c` | `ALPHA_HAS_BIT_BUILTINS` | `__builtin_popcountll`/`clzll`/`ctzll` (`CNT`/`CLZ`) | Same | `__builtin_popcountll`/`clzll`/`ctzll` | Scalar bit loops / 5-step mask |
| **Nibble-LUT `byte_zap()`** | `alpha/alpha_cpu.c` (`byte_zap`) | Unconditional (Portable C) | 2-lookup 16-entry LUT | Same | Same | Same |
| **`CMPBGE` & EV6 MVI SIMD** | `alpha/alpha_cpu.c` (`alpha_cmpbge`, `PERR`, `MINSB8`/`MAXSB8`/`MINUB8`/`MAXUB8`/`MINSW4`/`MAXSW4`) | `ALPHA_HAS_NEON` / `ALPHA_HOST_X86_64 \|\| ALPHA_HOST_LITTLE_ENDIAN` | ARM64 NEON (`vcge_u8`, `vabd_u8`+`vaddlv_u8`, `vmin`/`vmax`) | Same | Branchless 64-bit SWAR `CMPBGE`; scalar MVI | Scalar loops |
| **ARM64 Basic-Block JIT (Chained, Self-Loops, KSEG Fast Path, FP/NEON Ops, Alias-Safe SMC)** | `alpha/alpha_jit.h`, `alpha/alpha_jit.c`, `alpha/alpha_cpu.c`, `alpha/alpha_ev5_pal.c`, `alpha/alpha_ev6_pal.c` | `ALPHA_HAS_ARM64_JIT` | `MAP_JIT` (`64 MB` arena, `16K sets × 2-way` = `32K` slots) + `pthread_jit_write_protect_np` + `sys_icache_invalidate` (default on; runtime `SET CPU [NO]JIT` and compile-time `ALPHA_JIT_ENABLE=0`). Register-budgeted (`w27`, `ALPHA_JIT_CHAIN_BUDGET=256`) intra-page direct block chaining (`B imm26` backpatching) and zero-reload/zero-flush backward self-loops; zero-uTLB `MODE_K` KSEG inline fast path (`SPEN_43`/`48`/`32`, RAM-bounded, atomic `jit_code_bitmap` SMC + SMP LL/SC coherency guard on stores); `(asn, cm)`/`ASM`/`KSEG` uTLB tag check; inline `MULL`/`MULQ`/`UMULH`, 6-insn NEON `CMPBGE`, `SEXTB`/`SEXTW`, `LDT`/`STT`/`LDS`/`STS`, `CPYS`/`CPYSN`/`CPYSE`, `FCMOV*`, `FB*`, `IMB` (`CALL_PAL 0x86`), and `RDUNIQUE`/`WRUNIQUE` (`0x9E`/`0x9F`); UP `MB`/`WMB` no-op & inline LL/SC, SMP `DMB ISH`/`DMB ISHST` & C `alpha_llsc_lock` helper | Linux dual-mapped `memfd_create` (separate RX + RW mappings, zero `mprotect()` TLB shootdowns; `mprotect` fallback) + `__builtin___clear_cache` (default on) | Compiled out (`typedef int alpha_jit_unused_tu_t;`) | Compiled out |

### 4. Multi-Threaded SMP, Async I/O & `cond_timedwait` Idle Parking (Phase 3)

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **Per-vCPU State & Disjoint JIT Arenas** | `alpha/alpha_smp.h`, `alpha/alpha_smp.c`, `alpha/alpha_jit.c` (`ALPHA_VCPU`, `ALPHA_JIT_STATE`) | C11 `_Thread_local` / `pthread` | Disjoint `64 MB` arena, `jit_cache`, `chain_sites`, and uTLB per vCPU; strict lock order `io -> tlb_ipi -> llsc -> jit_bm` | Same | Per-vCPU state & lock order (JIT compiled out) | Same |
| **Atomic `jit_code_bitmap` & Deferred SMC** | `alpha/alpha_jit.c`, `alpha/alpha_smp.c` (`alpha_smp_broadcast_phys_inval`, `alpha_smp_drain_pending`) | C11 `<stdatomic.h>` | Relaxed bitmap loads on KSEG store fast path; `alpha_jit_bm_lock` on cold `0→1` transitions + sibling shootdown; lock-free/ring drain at safe JIT entry points | Same | Same | Same |
| **SMP `LL/SC` & `MB`/`WMB` Barriers** | `alpha/alpha_smp.c` (`alpha_smp_ldl_l`..`stq_c`), `alpha/alpha_jit.c`, `alpha/alpha_cpu.c` | Unconditional (`alpha_ncpus > 1`) | Zero-overhead UP `lock_flag` & `MB`/`WMB` no-op when `ncpus == 1`; 64B-aligned `alpha_llsc_lock` + `DMB ISH`/`DMB ISHST` when `ncpus > 1` | Same | Same | Same |
| **Dedicated Async I/O Worker Thread** | `alpha/alpha_smp.c` (`alpha_aio_submit`, `alpha_aio_drain`), `alpha/alpha_isp1020.c` | Unconditional (`alpha_ncpus > 1 && alpha_aio_enab`) | Offloads ISP1020 request queue processing off vCPU threads; DMA-to-RAM publishes via `alpha_ifetch_invalidate_phys()` before completion IRQ | Same | Same | Same |
| **`pthread_cond_timedwait` Idle Parking + JIT Idle Fix** | `alpha/alpha_smp.c` (`alpha_smp_idle_wait`, `alpha_smp_wake_cpu`), `alpha/alpha_cpu.c`, `alpha/alpha_ev5_pal.c`, `alpha/alpha_ev6_pal.c` | Unconditional (`sim_idle_enab`) | Detects tight read-only loops inside both interpreter & ARM64 JIT plus `WTINT`; parks via `pthread_cond_timedwait` capped at `1 ms` and wakes immediately on IRQ/IPI/stop | Same | Same | Same |
| **COM1 / SCC / `CCB_GETC` Empty-RX Poll Yield** | `alpha/alpha_smp.{h,c}` (`alpha_smp_note_uart_poll`, `alpha_smp_note_uart_activity`, `alpha_smp_check_idle_park`), `alpha/alpha_defs.h`, `alpha/alpha_isa.c`, `alpha/miata/miata_io.c`, `alpha/dec3000/dec3000_io.c`, `alpha/alcor/alcor_io.c`, `alpha/clipper/clipper_io.c` | Unconditional (`sim_idle_enab`) | After `4096` consecutive empty-RX polls (`COM1` LSR, `SCC` RR0 ch1, or `CCB_GETC`), yields via bounded `1 ms` `pthread_cond_timedwait` **outside** `alpha_io_lock`, resets `sim_interval = 0` on wake, and clears/wakes immediately on RX/TX activity; drops SRM `>>>` idle CPU from `98.1–99.0%` to `0.6–1.9%` | Same | Same | Same |
