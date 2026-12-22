# Dual Intel Pentium Pro 200 (`x86`) Performance Optimizations

This document catalogs the host capability guards, optional ARM64 JIT backend, and portable C fallbacks in `x86/`.

## Host Capability Guards (`x86/x86_caps.h`)

| Macro | Meaning | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|
| `X86_OS_APPLE` / `X86_OS_LINUX` | Host OS detection | `1` / `0` | `0` / `1` | `0` / `1` | `0` / `0` |
| `X86_HOST_ARM64` / `X86_HOST_X86_64` | Host ISA detection | `1` / `0` | `1` / `0` | `0` / `1` | `0` / `0` |
| `X86_HOST_LITTLE_ENDIAN` | Little-endian host layout | `1` | `1` | `1` | `0` (or `1` if LE) |
| `X86_JIT_ENABLE` | Compile-time JIT switch (`-DX86_JIT_ENABLE=0` to force off) | `1` (default) / `0` | `1` (default) / `0` | `1` (ignored) / `0` | `1` (ignored) / `0` |
| `X86_HAS_ARM64_JIT` | `X86_JIT_ENABLE && X86_HOST_ARM64 && (APPLE \|\| LINUX)` | `1` (default) / `0` | `1` (default) / `0` | `0` (forced) | `0` (forced) |

---

## Optimization Catalog

| Optimization | Files / Functions | Guard | macOS ARM64 | Linux ARM64 | Linux x86_64 | Portable C Fallback |
|---|---|---|---|---|---|---|
| **ARM64 Real-Mode Basic-Block JIT** | `x86/x86_caps.h`, `x86/x86_jit.h`, `x86/x86_jit.c`, `x86/x86_cpu.c` | `X86_HAS_ARM64_JIT` | `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate`; runtime toggle via `SET CPU JIT` / `SET CPU NOJIT` (default OFF at runtime until 32-bit PM coverage is added) | `mprotect` W^X + `__builtin___clear_cache`; same runtime toggle | Compiled out via `static inline` stubs in `x86_jit.h` (`typedef int x86_jit_unused_tu_t;` in `x86_jit.c`) | Compiled out via `static inline` stubs |
| **JIT Self-Modifying Code (SMC) Page Bitmap** | `x86/x86_jit.c` (`x86_jit_invalidate_phys`) | `X86_HAS_ARM64_JIT` | 4 KB physical-page bitmap over 64 MB RAM bumps global generation counter and quarantines pages modified >4× | Same | `static inline` no-op | `static inline` no-op |
| **Dirty-Flagged Framebuffer Refresh (30 Hz)** | `x86/x86_vga.c` (`x86_vga_refresh`) | `USE_SIM_VIDEO && HAVE_LIBSDL` | Re-renders ARGB8888 surface only when `vga.dirty` is set and ≥33 ms elapsed; dynamic SDL2 window resize (`640×400` → `640×480` → `800×600` → `1920×1080`) | Same | Same | Headless PPM screenshot renderer (`SET VGA SCREENSHOT=`) |

## ARM64 JIT Invariants (`x86/x86_jit.c`)

1. **Struct-layout safety**: Every guest CPU field offset is derived via `offsetof(X86_CPU_CTX, ...)` — never hardcoded.
2. **Scope boundary**: Compiles only non-paged (`CR0.PG == 0`) 16-bit code (`!CS.db32`) basic blocks without segment/rep/size overrides; all paged 32-bit Protected Mode, V86, I/O, and exception paths fall back transparently to the exact portable C interpreter (`x86_step()`).
3. **Coherency**: Every physical RAM write calls `x86_jit_invalidate_phys(pa, len)` so BIOS shadowing, DOS overlays, and self-modifying decompressors never execute stale translated code.
4. **Compile-time & runtime override**: Build with `CFLAGS_G="-DX86_JIT_ENABLE=0"` to remove all JIT codegen completely, or toggle at the `sim>` prompt with `SET CPU JIT` / `SET CPU NOJIT` and inspect counters via `SHOW CPU JIT`.
