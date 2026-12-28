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
| **ARM64 32-Bit PM + 16-Bit PM/RM Basic-Block JIT** | `x86/x86_caps.h`, `x86/x86_jit.h`, `x86/x86_jit.c`, `x86/x86_cpu.c` | `X86_HAS_ARM64_JIT` | Default ON (`MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate`); 64 MB arena, 2-way set-associative `jit_cache` (`32K sets × 2 ways` = 64K slots), all 8 GPRs (`EAX..EDI`) pinned in `W24..W28, W6..W8`, direct 32-bit block chaining (`JIT_CHAIN_BUDGET=4096` with pinned GPRs live), `NZCV` compare-branch fusion (`Jcc`/`CMOVcc`/`SETcc`), page-chunked `REP MOVS/STOS` + `x86_jit_invalidate_phys_range`, inline `FS:`/`GS:` bases, intra-block dead-flag elimination, `CMOVcc -> CSEL`, inline TLB load/store, hot 32-bit + 16-bit PM (`D=0`) + 16-bit RM ops | Default ON (`mprotect` W^X + `__builtin___clear_cache`) | Compiled out via `static inline` stubs in `x86_jit.h` | Compiled out via `static inline` stubs |
| **Per-Page SMC 64B Line Mask & Exponential Cooldown** | `x86/x86_jit.c` (`x86_jit_page_is_code`, `jit_page_lines`, `x86_jit_invalidate_phys`, `x86_jit_invalidate_phys_range`) | `X86_HAS_ARM64_JIT` | 4 KB physical-page bitmap + 64-byte line mask (`jit_page_lines[]`) avoids false-sharing SMC on mixed code/data pages; `JIT_SMC_LIMIT=8` triggers exponential cooldown backoff (`128..16384` hits) to tame mixed code/data V86/16-bit thrashing | Same | `static inline` no-op | `static inline` no-op |
| **Zero-Overhead `CR4.PGE` Global Pages** | `x86/x86_cpu.c`, `x86/x86_defs.h` (`x86_tlb_flush_nonglobal`, `nonglob_rd/wr`) | Portable C | Stashes `PTE.G` in unused bit 0 of `paddr_base` + 512 B non-global dirty bitmap swept on `MOV CR3` (~100 ns); zero extra JIT load/store instructions | Same | Same | Same |
| **Per-vCPU SMP Arenas & Atomic `LOCK` RMW** | `x86/x86_cpu.c` (`x86_atomic_rmw*`), `x86/x86_jit.c` (`jit_vcpu[]`, `emit_pm32_lock_rmw`) | Portable C11 (`<stdatomic.h>`) / `X86_HAS_ARM64_JIT` | Eliminates global `x86_cur`; per-vCPU 64 MB JIT arenas, caches, and Software TLBs; `_Atomic jit_page_gen[]`; ARM64 `LDAXR`/`STLXR` for `LOCK` RMW (`XCHG`, ALU, `INC/DEC`, `CMPXCHG`, `XADD`, `BTS/BTR/BTC`) | Same | C11 `__atomic_*` RMW + portable per-vCPU TLBs | Same |
| **2-Thread Dual-P6 SMP & Monotonic I/O Thread** | `x86/x86_cpu.c` (`x86_ap_thread_fn`), `x86/x86_chipset.c` (`x86_io_thread_fn`) | POSIX Threads (`CLOCK_MONOTONIC`) | Dedicated AP vCPU thread + dedicated wall-clock I/O thread (PIT/RTC/VGA/SLiRP/SB16) under strict lock order `x86_mem_lock` → `x86_apic_lock` → `x86_io_lock`; Fixed/Lowest-Priority IPI + `_Atomic lapic_irr` | Same | Same | Same |
| **Event-Driven `HLT` Idle Parking** | `x86/x86_cpu.c` (`x86_cpu_wait_hlt`, `x86_cpu_wake`), `x86/BIOS/isr/int16_keyboard.asm`, `int15_at.asm` | POSIX `pthread_cond_timedwait` | Parks halted vCPUs (`HLT` with `IF=1`, BIOS `INT 16h` `keyb_get`, `INT 15h AX=5305h`) on condition variables woken immediately by PIC/LAPIC/IPI; cuts Win95C & PC-DOS 2000 idle host CPU from ~100% to `0.1%–0.3%` | Same | Same | Same |
| **Monotonic Timer & Device Pacing** | `x86/x86_chipset.c` (`x86_chipset_tick`, `x86_io_thread_fn`) | Portable C (`CLOCK_MONOTONIC`) | Paces PIT IRQ 0 and VGA/NE2000/SB16 polling by monotonic wall-clock deadlines (with 200K-step Win95 `NDIS.VXD` calibration cap) so JIT speedups never overdrive guest timers or audio | Same | Same | Same |
| **Dirty-Flagged Framebuffer Refresh (30 Hz)** | `x86/x86_vga.c` (`x86_vga_refresh`) | `USE_SIM_VIDEO && HAVE_LIBSDL` | Re-renders ARGB8888 surface only when `vga.dirty` is set and ≥33 ms elapsed; dynamic SDL2 window resize (`640×400` → `1920×1080`) | Same | Same | Headless PPM screenshot renderer (`SET VGA SCREENSHOT=`) |
| **Wave 4 SMP Lock-Free Hints & Fast Paths (`P1`/`P2`/`P3`/`P8`)** | `x86/x86_chipset.c`, `x86/x86_cpu.c`, `x86/x86_vga.c`, `x86/x86_jit.c` | Portable C11 (`<stdatomic.h>`) / `X86_HAS_ARM64_JIT` | Per-CPU `_Atomic` IRQ hints (`x86_pic_irq_hint`, `x86_lapic_irq_hint[]`) + load-before-exchange `tlb_flush_*_req` (`P1`); double-buffered VGA frame snapshot under lock with unlocked pixel conversion + SDL2 `vid_draw`/`vid_refresh` (`P2`); lockless BIOS ROM check before MMIO lock + direct `x86_vga_lfb_direct()` host-pointer path (`P3`); 4× 65536-entry 8/16-bit port dispatch caches + batched IDE `REP INSW/INSD/OUTSW/OUTSD` (`P8`); zero-overhead UP / AArch64 `LDAR`/`STLR` + `DMB ISH` SMP TSO gated by `x86_smp_is_active()` (`B6`) | Same | Same (portable C) | Same (portable C) |

## Benchmark Summary (Apple Silicon `mac-arm64`, Windows 95 OSR 2.5 Cold Boot to 800×600 Desktop)

| Configuration | Cold Boot to Desktop | Notes |
|---|---|---|
| Baseline portable C interpreter (`41b04826`) | `~115 s` | 4× byte page-table walk per 32-bit access + per-insn `setjmp` |
| Software TLB + direct RAM fast path (`SET CPU NOJIT`) | `~45 s` (`2.6×`) | Portable C across all hosts |
| Pre-Wave-1 ARM64 JIT (`428c20d7`) | `< 9 s` (`~39.4 MIPS`) | `24.5%` JIT coverage (`192.9M / 788.4M` at `t=20s`, `59.0M` execs) |
| **Wave 1 ARM64 JIT (GPR pin + 16-PM + `FS:`/`GS:` + 64B SMC + `CR4.PGE`)** | `< 8 s` (`~69.4 MIPS`) | `74.0%` JIT coverage (`873.6M / 1180.6M` at `t=17s`, `487.9M` execs, `2` arena resets) |
| **Wave 2A ARM64 JIT (Block Chaining + NZCV Fusion + Page `REP` + Exp. SMC)** | **`t=11 s` (incl. DOS ping)** | **`74.4%` JIT coverage** (`1,435.1M / 1,928.9M`, `0` arena resets, `857` SMC invals vs `309,972` prior) |
| **Phase 3 (SMP + Monotonic I/O Thread + `HLT` Idle Parking)** | **`10 s` (Win95C `74.2%` JIT; `0.1–0.3%` idle CPU)** | **`0` arena resets**, Win95C desktop `0.1–0.3%` host CPU, PC-DOS 2000 `0.1–0.2%` host CPU, `-DX86_JIT_ENABLE=0` parity verified |
| **Wave 4 (`P1`/`P2`/`P3`/`P8` + Full AArch64 SMP TSO)** | **5/5 `os_regress` PASS in `135.1 s`** | Dual-P6 SMP (`NCPUS=2`, full `LDAR`/`STLR`+`DMB ISH` TSO): NT 4.0 Server `HALMPS` (`70.9%` JIT, `19.7B` insns, `4/4` `PING 10.0.2.2`) & Win2K Pro SP4 (`76.9%` JIT, `28.1B` insns, `16-bpp S3`, `4/4` `PING 10.0.2.2`); Win95C `18.3 s`, Win98SE `22.7 s`, NT4 `25.8 s`, Win2K `35.3 s`, PC-DOS `14.4 s` |

## ARM64 JIT Invariants (`x86/x86_jit.c`)

1. **Struct-layout safety**: Every guest CPU field offset is derived via `offsetof(X86_CPU_CTX, ...)` — never hardcoded.
2. **Scope boundary**:
   - **32-bit flat Protected Mode**: Eligible when `CR0.PE=1`, `!EFLAGS.VM`, `!EFLAGS.TF`, `CS.db32=1`, `SS.db32=1`, `CS`/`DS`/`ES`/`SS` bases `== 0`, and limits `== 0xFFFFFFFF`. Inline `FS:`/`GS:` segment bases supported; all 8 x86 GPRs (`EAX..EDI`) pinned in `W24..W28, W6..W8`. Blocks never cross a 4 KB page boundary (`page_lin + off`).
   - **16-bit Protected Mode (`D=0`)**: Eligible when `CR0.PE=1`, `!EFLAGS.VM`, `!EFLAGS.TF`, `!CS.db32`, `!SS.db32`, `(CS.access & 0x08)`, paged via Software TLB (`em_tlb_load`/`em_tlb_store`) with dynamic `segc[seg].base`.
   - **16-bit Real Mode**: Eligible only when `!CR0.PE && !CR0.PG && !CS.db32 && !EFLAGS.TF`, strictly within a single 4 KB physical page.
   - All V86, I/O, FPU, and privileged paths fall back transparently to `x86_step()`.
3. **Demand-paging (`#PF`) safety**: Every inline TLB-miss slow path spills pinned GPRs (in 32-bit PM) and records `step_eip`, `eip`, and `step_esp` before invoking `x86_jit_mem_rd/wr*`; `x86_exception()` unwinds cleanly via `longjmp(x86_fault_jb, 1)`.
4. **Coherency**: Every physical RAM write invokes `x86_jit_invalidate_phys(pa)` (or `x86_jit_invalidate_phys_range(pa, len)` for page-chunked `REP MOVS/STOS` and `x86_lin_wr_buf`), checking the 64-byte line mask `jit_page_lines[pg]` and bumping `jit_page_gen[pg]` only on code-line hits (`JIT_SMC_LIMIT=8` with exponential cooldown backoff). `jit_mark_page()` flushes `tlb_wr` when a new code page is marked so write-TLB fast paths never silently bypass SMC tracking, and chained PM32 exits verify `jit_page_gen[target_pg]` (plus `tlb_rd` tag/`paddr_base` across pages).
5. **Timer & event synchronization**: `sim_instr()` advances `sim_interval` and `x86_chipset_tick(steps)` by the actual JIT instruction count `jn`, and `x86_chipset_tick()` paces PIT IRQ 0 and VGA/NE2000/SB16 polling via `CLOCK_MONOTONIC` deadlines (with a 200K-step Win95 `NDIS.VXD` calibration cap).
6. **Compile-time & runtime override**: Build with `CFLAGS_G="-DX86_JIT_ENABLE=0"` to remove all JIT codegen completely, or toggle at the `sim>` prompt with `SET CPU JIT` / `SET CPU NOJIT` and inspect counters via `SHOW CPU JIT`.
