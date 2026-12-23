<!--
Copyright (c) 2026 Richard Fogle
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
| **Async Disk I/O** | `MIPS/mips_caps.h` | `MIPS_ASYNC_DISK_IO` (requires `MIPS_HAS_PTHREAD`) | Enables pthread-backed async disk I/O where supported | Same | Same | Synchronous disk I/O |
| **ARM64 Basic-Block JIT (32 MB arena, 64K 2-way cache, chaining, `MULT`/`LWL-R`)** | `MIPS/mips_jit.h`, `MIPS/mips_jit.c` (`mips_jit_exec`, `mips_jit_page_has_code`, `mips_jit_stats`), `MIPS/mips_cpu.c` | `MIPS_HAS_ARM64_JIT` | `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate` (default-on since `a00a914a`). 32 MB code arena, 64K-slot 2-way set-associative cache (`32K sets × 2 ways`, lowest-hits eviction), physical-page + mode-only keying, slice-budgeted (`min(sim_interval, compare_delta, 4096)`) direct block chaining via shared trampoline + 3-insn self-loops, `MOVN`-compact immediates, inline `ll_bit` clear, inline `MULT`/`MULTU`/`MFHI`/`MFLO` and `LWL`/`LWR`/`SWL`/`SWR`, kernel `KSEG0/1` fast path with `uTLB` fallback (IRIX `KSEG2`-safe), decoded `CACHE` (`0x2F`), mapped `utlb_write` SMC exclusion (bitmap check retained on unmapped `KSEG0`/`KSEG1`), and `arena_used`/`arena_resets` telemetry | Dual RW/RX `memfd_create` alias (`MIPS_JIT_USE_MEMFD=1`, runtime `mprotect` fallback) + `__builtin___clear_cache` | Compiled out (inline fallback stubs) | Compiled out (inline fallback stubs) |

## Override & Fallback Testing

- Disable the ARM64 JIT at compile time: pass `-DMIPS_JIT_ENABLE=0` in `CFLAGS_G` (remember to remove `BIN/<sim>` before rebuilding when switching `0` ↔ `1`).
- Simulate a non-ARM64 host on an ARM64 machine: pass `-DMIPS_HOST_ARM64=0` in `CFLAGS_G` (supported via the `#ifndef` guards added to `MIPS/mips_caps.h`).
