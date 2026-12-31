<!--
Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
SPDX-License-Identifier: BSD-3-Clause
-->

# MIPS Performance Optimizations

This document catalogs every CPU, MMU, TLB, I/O, and architecture-aware optimization in `MIPS/`, its compile-time guard, and its behavior across all supported host targets.

## Host Capability Guards (`MIPS/mips_caps.h`)

| Macro | Meaning | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|
| `MIPS_JIT_OS_APPLE` / `MIPS_JIT_OS_LINUX` | Host OS detection | `1` / `0` | `0` / `1` | `0` / `1` | `0` / `0` |
| `MIPS_HOST_ARM64` / `MIPS_HOST_X86_64` | Host ISA detection (`#ifndef`-guarded for override testing) | `1` / `0` | `1` / `0` | `0` / `1` | `0` / `0` |
| `MIPS_HAS_PTHREAD` | POSIX pthread availability | `1` | `1` | `1` | `0` |
| `MIPS_FAST_TLB` | Direct-mapped uTLB (`utlb_read`, `utlb_write`, `utlb_ifetch`) + `ifetch_page` | `1` (default) | `1` (default) | `1` (default) | `0` (architectural TLB) |
| `MIPS_BATCH_INTERVAL` | Batched SIMH `sim_interval` countdown / event dispatch | `1` (default) | `1` (default) | `1` (default) | `0` (per-instruction check) |
| `MIPS_ASYNC_DISK_IO` | Asynchronous pthread-backed disk I/O (defaults to `MIPS_HAS_PTHREAD`) | `1` (default) | `1` (default) | `1` (default) | `0` (synchronous I/O) |
| `MIPS_JIT_ENABLE` | User override for ARM64 basic-block JIT (`-DMIPS_JIT_ENABLE=0` disables) | `1` (default) / `0` | `1` (default) / `0` | `0` (forced) | `0` (forced) |
| `MIPS_JIT_USE_MEMFD` | Dual RW/RX `memfd_create` W^X alias mapping (eliminates per-block `mprotect`) | `0` (`MAP_JIT`) | `1` (default, runtime fallback) | `0` | `0` |
| `MIPS_HAS_ARM64_JIT` | `MIPS_JIT_ENABLE && MIPS_HOST_ARM64 && (APPLE \|\| LINUX)` | `1` (default) / `0` | `1` (default) / `0` | `0` (forced) | `0` (forced) |

---

## Optimization Catalog

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **Direct-Mapped uTLB (4096-entry, split I/D gen) & `ifetch_page`** | `MIPS/mips_defs.h`, `MIPS/mips_mmu.c`, `MIPS/mips_cpu.c` (`utlb_igen`, `utlb_dgen`, `utlb_read`, `utlb_write`, `utlb_ifetch`, `ifetch_page`, `mips_utlb_evict_tlb_entry`) | `MIPS_FAST_TLB` | 4096-entry (`#ifndef MIPS_UTLB_SIZE` override) O(1) lookup with split I/D generation counters, zero-flush `tlbr`/invalid-slot `tlbwi`/`tlbwr`, targeted `PageMask`-span eviction, and `asid_ctx`-tagged `ifetch_page`; 32-byte `MIPS_UTLB_ENTRY` layout checked by compile-time assertion in `mips_jit.c` | Same | Same | Architectural TLB walk |
| **Batched Interval Accounting** | `MIPS/mips_caps.h`, `MIPS/mips_cpu.c` | `MIPS_BATCH_INTERVAL` | Reduces per-instruction `sim_interval` overhead | Same | Same | Per-instruction interval check |
| **Async Disk I/O** | `MIPS/mips_async_io.h`, `MIPS/mips_async_io.c`, `MIPS/ip22/ip22_wdsc.c`, `MIPS/mips_tc_asc.c` | `MIPS_ASYNC_DISK_IO` (requires `MIPS_HAS_PTHREAD`) | Dedicated pthread worker thread offloads DMA disk I/O (`pread`/`pwrite` or container work fn) without touching `MIPS_CPU`; short UP synchronous transfers (`<= 16 KB`) execute inline to avoid redundant condvar round-trips; `aio_worker_main` wakes idle CPUs only when `done_cb != NULL` | Same | Same | Synchronous disk I/O |
| **Idle Parking (`SET CPU IDLE`)** | `MIPS/mips_cpu.c` (`mips_idle_park`, `mips_idle_wake`, `idle_gpr_sig`), `MIPS/mips_jit.c` (`idle_dirty`) | `MIPS_HAS_PTHREAD` | `pthread_cond_timedwait` (capped at `min(compare_deadline, 2 ms)`) gated by atomic `mips_idle_waiters` (Dekker `seq_cst` pair with `mips_idle_seq`, lost-wakeup recheck under `mips_idle_lock`, `mips_irq_set()` skips redundant wake when bit already set). Requires unchanged 20-GPR `idle_gpr_sig()` + zero stores (`idle_jit_streak >= 64`) so tight read-only loops (`memcmp`/`strlen`/CRC) and short boot spin-waits never false-park. Proportional `CP0_COUNT` (100 MHz `PClock/2`, clamped cleanly at `CP0_COMPARE` with `CAUSE_IP7`) and CPU-0 `sim_interval` wall-clock catch-up on wake keep both `CP0_COMPARE` and `sim_activate_after()` timers (`ip22_pit_svc`, Magnum R4030 interval timer, SSC 100 Hz ICCS) running under `SET CPU IDLE` (live IRIX 6.5.22m `sleep 5` wall-clock: `1.06s` JIT / `4.04s` NOJIT; Windows NT 4.0 GUI logon: `50.7s` JIT / `33.0s` NOJIT). `NOIDLE` remains default in `human_testing/mips/` until Director reviews Wave 4 numbers | Same | Same | Busy-poll |
| **Per-vCPU ARM64 Basic-Block JIT (32 MB arena/vCPU, 64K 2-way cache, atomic SMC)** | `MIPS/mips_jit.h`, `MIPS/mips_jit.c` (`MIPS_JIT_STATE`, `mips_jit_exec`, `mips_jit_page_has_code`, `mips_jit_stats`), `MIPS/mips_cpu.c` | `MIPS_HAS_ARM64_JIT` | `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate` (default-on since `a00a914a`). Per-vCPU `MIPS_JIT_STATE` with true 1-pthread-per-vCPU concurrency on 4-CPU `isis` (thread-local CPU ID, atomic `ext_irq_mask`, deferred CPU-0 event queue `mips_event_activate`/`cancel`, lock-free RAM & ROM reads + `mips_bus_lock` on MMIO, `Ctrl-E` -> `CONT` secondary-vCPU pause/resume, clean `pthread_join` teardown), 32 MB code arena, 64K-slot 2-way set-associative cache (`32K sets × 2 ways`, lowest-hits eviction), shared `_Atomic` `jit_code_bitmap` (set-before-read in `compile_block()`, relaxed `LDR` on `ncpus == 1`, acquire/`LDAR` on `ncpus > 1`) + lock-free per-vCPU invalidation mailbox, `mips_llsc_lock`/`mips_ll_active_mask` 8-byte `~7ULL` cross-vCPU `LL`/`SC` coherence (`DMB ISH` post-`STR`), slice-budgeted direct block chaining via shared trampoline + dynamic `JR`/`JALR` chaining (`tramp_dyn_off` KSEG0/1 + `utlb_ifetch` lookup) + tight self-loops (`loop_entry_idx` skipping 6-GPR spill/reload on back-edge), MIPS-II/III Branch-Likely (`BEQL`/`BNEL`/`BLEZL`/`BGTZL`/`BLTZL`/`BGEZL`/`BLTZALL`/`BGEZALL`), 2-insn KSEG0/1 check (`LSR`/`ASR` + `AND #0x1FFFFFFF`), `MOVN`-compact immediates, inline `MULT`/`MULTU`/`MFHI`/`MFLO` and `LWL`/`LWR`/`SWL`/`SWR`, kernel `KSEG0/1` fast path with `uTLB` fallback (IRIX `KSEG2`-safe), decoded `CACHE` (`0x2F`), and `arena_used`/`arena_resets` telemetry | Dual RW/RX `memfd_create` alias (`MIPS_JIT_USE_MEMFD=1`, runtime `mprotect` fallback) + `__builtin___clear_cache` | Compiled out (inline fallback stubs) | Compiled out (inline fallback stubs) |
| **Bulk DMA `memcpy` + Per-Segment SMC Invalidation** | `MIPS/ip22/ip22_wdsc.c`, `MIPS/ip22/ip22_sq.c`, `MIPS/news/news_spifi.c`, `MIPS/kn05/kn05_io.c`, `MIPS/kn210/kn210_io.c` | Portable C | Replaces byte-by-byte `mips_phys_read`/`write` DMA loops with direct RAM `memcpy()` (via `ip22_dma_ram_ptr()` on split >368 MB Indigo2 RAM, 4 KB page-chunk `memcpy` on SPIFI/IOASIC, 512 B CQBIC page-chunk `memcpy` on KN210) followed by one `mips_ifetch_invalidate_phys()` per descriptor/page | Same | Same | Same |
| **Framebuffer Dirty-Row, Stationary Cursor & Palette LUT Caching** | `MIPS/ip22/ip22_newport.c`, `MIPS/magnum/magnum_g364.c`, `MIPS/news/news5000_xa.c`, `MIPS/kn01/kn01_fb.c`, `MIPS/mips_tc_fb.c`, `MIPS/kn05/maxine_io.c` | `USE_SIM_VIDEO` | Caches `vid_map_rgb()` palette/cursor LUTs across all 6 framebuffers (eliminating per-pixel `vid_map_rgb()` calls at 60 Hz), adds per-row dirty tracking + contiguous-span `vid_draw()` on G364 (`magnum`) and XA (`news5000`), and adds `curs_dirty` tracking in `ng1_svc()` so stationary cursors stop dirtying 32–64 rows at 60 Hz | Same | Same | Headless / `NOWINDOW` |
| **FPU Default-Rounding Fast Path** | `MIPS/mips_fpu.c` (`fpu_set_host_rm`) | Portable C | Skips `fesetround()` syscalls/FPCR writes when `FCSR.RM == 0` (IEEE RNE default) and on non-rounding ops (`MOV`/`ABS`/`NEG`/`C.cond`/`TRUNC`/`CEIL`/`FLOOR`), with exact IEEE RNE `fpu_round_rne()` and UB-free overflow/NaN clamping | Same | Same | Same |

## Override & Fallback Testing

- Disable the ARM64 JIT at compile time: pass `-DMIPS_JIT_ENABLE=0` in `CFLAGS_G` (remember to remove `BIN/<sim>` before rebuilding when switching `0` ↔ `1`).
- Simulate a non-ARM64 host on an ARM64 machine: pass `-DMIPS_HOST_ARM64=0` in `CFLAGS_G` (supported via the `#ifndef` guards added to `MIPS/mips_caps.h`).
