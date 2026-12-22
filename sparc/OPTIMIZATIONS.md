# SPARC (`sun4u` / Ultra 5) Performance Optimizations

This document catalogs every CPU, MMU, TLB, I/O, and architecture-aware optimization in `sparc/`, its compile-time guard, and its behavior across all supported host targets.

## Host Capability Guards (`sparc/sparc_caps.h`)

| Macro | Meaning | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|
| `SPARC_OS_APPLE` / `SPARC_OS_LINUX` | Host OS detection | `1` / `0` | `0` / `1` | `0` / `1` | `0` / `0` |
| `SPARC_HOST_ARM64` / `SPARC_HOST_X86_64` | Host ISA detection | `1` / `0` | `1` / `0` | `0` / `1` | `0` / `0` |
| `SPARC_HOST_LITTLE_ENDIAN` | Little-endian host RAM layout | `1` | `1` | `1` | `0` (or `1` if LE) |
| `SPARC_HAS_BIT_BUILTINS` | GCC/Clang `__builtin_bswap*` / `__builtin_popcountll` | `1` | `1` | `1` | `0` |
| `SPARC_FAST_TLB` | 256-entry direct-mapped uTLB + 8 KB `ifetch_page` | `1` (default) | `1` (default) | `1` (default) | `0` (architectural TLB) |
| `SPARC_HAS_ARM64_JIT` | `SPARC_JIT_ENABLE && SPARC_HOST_ARM64 && (APPLE \|\| LINUX)` | `1` (default) / `0` | `1` (default) / `0` | `0` (forced) | `0` (forced) |

---

## Optimization Catalog

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **8 KB `ifetch_page` + 256-Entry `utlb`** | `sparc/sparc_defs.h`, `sparc/sparc_mmu.c` (`sparc_ifetch_fast`, `sparc_asi_load`, `sparc_asi_store`) | `SPARC_FAST_TLB` | O(1) `(va >> 13) & 0xFF` uTLB + 8 KB `ifetch_page` for RAM & PROM | Same | Same | Architectural 64-entry iTLB/dTLB |
| **Big-Endian `memcpy` + `bswap` RAM Fast Path** | `sparc/sparc_defs.h` (`sparc_ram_load_be`, `sparc_ram_store_be`), `sparc/sparc_mmu.c`, `sparc/ultra5/ultra5_io.c` | `SPARC_HOST_LITTLE_ENDIAN && SPARC_HAS_BIT_BUILTINS` | Inlined `memcpy` + `__builtin_bswap16/32/64` | Same | Same | Portable byte-shift loop |
| **Dirty-Flag Interrupt Evaluation** | `sparc/sparc_cpu.c` (`sim_instr`), `sparc/sparc_mmu.c`, `sparc/ultra5/ultra5_io.c` | Unconditional (Portable C) | Evaluates `sparc_check_irqs()` / `SOFTINT` only when `sparc_irq_dirty` is set | Same | Same | Same |
| **Hardware `POPC`** | `sparc/sparc_cpu.c` | `SPARC_HAS_BIT_BUILTINS` | `__builtin_popcountll` | Same | Same | Bit-counting loop |
| **Static 64 KB CMD646 BMDMA Buffer** | `sparc/ultra5/ultra5_io.c` | Unconditional (Portable C) | Transfers a full PRD entry without per-IO `malloc`/`free` | Same | Same | Same |
| **ARM64 Basic-Block JIT** | `sparc/sparc_jit.h`, `sparc/sparc_jit.c`, `sparc/sparc_cpu.c` | `SPARC_HAS_ARM64_JIT` | `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate` (default-on) | `mprotect` W^X + `__builtin___clear_cache` (default-on) | Compiled out (`typedef int sparc_jit_unused_tu_t;`) | Compiled out |
