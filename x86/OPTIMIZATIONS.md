# Dual Intel Pentium Pro 200 (`x86`) Performance Optimizations

This document catalogs the host capability guards, Software TLB, 32-bit Protected-Mode + 16-bit Real-Mode ARM64 JIT backend, and portable C fallbacks in `x86/`.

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
| **4096-Entry Direct-Mapped Software TLB** | `x86/x86_cpu.c` (`x86_tlbs`, `x86_lin_rd*`, `x86_lin_wr*`), `x86/x86_defs.h` | Portable C (`X86_HOST_LITTLE_ENDIAN` fast `memcpy`) | Active (shared by interpreter & JIT inline loads/stores) | Active | Active | Active |
| **Direct Guest RAM Physical Fast Path** | `x86/x86_chipset.c` (`phys_is_direct_ram`, `x86_phys_rd*`, `x86_phys_wr*`) | Portable C (`X86_HOST_LITTLE_ENDIAN`) | Skips peripheral dispatch for pure RAM `< 0xA0000` and `0x100000..mem_size` | Same | Same | Byte-wise LE fallback |
| **Hoisted Exception `setjmp()` Dispatch** | `x86/x86_cpu.c` (`sim_instr`) | Portable C99 (`volatile` state) | Eliminates per-instruction `setjmp`/sigmask overhead across both interpreter and JIT | Same | Same | Same |
| **ARM64 32-Bit PM + 16-Bit RM Basic-Block JIT** | `x86/x86_caps.h`, `x86/x86_jit.h`, `x86/x86_jit.c`, `x86/x86_cpu.c` | `X86_HAS_ARM64_JIT` | Default ON (`MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate`); 16 MB arena, 64K-slot cache, inline TLB load/store, hot 32-bit ALU/ModRM+SIB/stack/Jcc/CALL/RET/REP/IMUL/SETcc ops | Default ON (`mprotect` W^X + `__builtin___clear_cache`) | Compiled out via `static inline` stubs in `x86_jit.h` | Compiled out via `static inline` stubs |
| **Per-Page SMC Bitmap & Write-TLB Exclusion** | `x86/x86_jit.c` (`x86_jit_page_is_code`, `x86_jit_invalidate_phys`) | `X86_HAS_ARM64_JIT` | 4 KB physical-page bitmap over 64 MB RAM; compiled code pages are never cached in `tlb_wr`, so writes invalidate `jit_page_gen[pg]` with zero fast-path overhead on data pages | Same | `static inline` no-op | `static inline` no-op |
| **Dirty-Flagged Framebuffer Refresh (30 Hz)** | `x86/x86_vga.c` (`x86_vga_refresh`) | `USE_SIM_VIDEO && HAVE_LIBSDL` | Re-renders ARGB8888 surface only when `vga.dirty` is set and ≥33 ms elapsed; dynamic SDL2 window resize (`640×400` → `1920×1080`) | Same | Same | Headless PPM screenshot renderer (`SET VGA SCREENSHOT=`) |

## Benchmark Summary (Apple Silicon `mac-arm64`, Windows 95 OSR 2.5 Cold Boot to 800×600 Login)

| Configuration | Cold Boot to Login (`md5=4a13d43f`) | Notes |
|---|---|---|
| Baseline portable C interpreter (`41b04826`) | `~115 s` | 4× byte page-table walk per 32-bit access + per-insn `setjmp` |
| Software TLB + direct RAM fast path (`SET CPU NOJIT`) | `~45 s` (`2.6×`) | Portable C across all hosts |
| Software TLB + hoisted `setjmp` + 32-bit ARM64 JIT (`SET CPU JIT`, default) | **`< 9 s`** (`~13–15×`, **~39 MIPS**) | Warm reboot (`Start -> Restart`) back to login in `< 12 s` |

## ARM64 JIT Invariants (`x86/x86_jit.c`)

1. **Struct-layout safety**: Every guest CPU field offset is derived via `offsetof(X86_CPU_CTX, ...)` — never hardcoded.
2. **Scope boundary**:
   - **32-bit flat Protected Mode**: Eligible only when `CR0.PE=1`, `!EFLAGS.VM`, `!EFLAGS.TF`, `CS.db32=1`, `SS.db32=1`, `CS`/`DS`/`ES`/`SS` bases `== 0`, and limits `== 0xFFFFFFFF`. Blocks never cross a 4 KB page boundary (`page_lin + off`).
   - **16-bit Real Mode**: Eligible only when `!CR0.PE && !CR0.PG && !CS.db32 && !EFLAGS.TF`, strictly within a single 4 KB physical page.
   - All V86, 16-bit Protected Mode, segment-override, I/O, FPU, and privileged paths fall back transparently to `x86_step()`.
3. **Demand-paging (`#PF`) safety**: Every inline TLB-miss slow path records `step_eip`, `eip`, and `step_esp` before invoking `x86_jit_mem_rd/wr*`; `x86_exception()` unwinds cleanly via `longjmp(x86_fault_jb, 1)`.
4. **Coherency**: Every physical RAM write invokes `x86_jit_invalidate_phys(pa)`, bumping per-page `jit_page_gen[pg]` and quarantining heavily self-modifying pages (`>= 4` invalidations). `jit_mark_page()` flushes `tlb_wr` when a new code page is marked so write-TLB fast paths never silently bypass SMC tracking.
5. **Timer & event synchronization**: `sim_instr()` advances `sim_interval` and `x86_chipset_tick(steps)` by the actual JIT instruction count `jn` so PIT IRQ 0, VGA/keyboard polling, and NE2000 SLiRP polling stay synchronized with guest instruction counts.
6. **Compile-time & runtime override**: Build with `CFLAGS_G="-DX86_JIT_ENABLE=0"` to remove all JIT codegen completely, or toggle at the `sim>` prompt with `SET CPU JIT` / `SET CPU NOJIT` and inspect counters via `SHOW CPU JIT`.
