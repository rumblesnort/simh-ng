# Upstream Open SIMH Modifications Log

This file tracks **all** modifications made to upstream Open SIMH (`upstream/master`, base `87eb7d5e`) outside of our clean-room `alpha/`, `MIPS/`, `sparc/`, and `UPSTREAM_CHANGES.md` additions.

When rebasing or merging a new upstream Open SIMH release, re-apply or verify each item below.

## 1. Core SIMH Framework (3 files)
- **`sim_timer.c`** (`PRIORITY_BELOW_NORMAL`):
  - Wrapped `sched_priority.sched_priority = min_prio` in `#if defined(__APPLE__)` early return (`SCPE_OK`) so Apple Silicon QoS does not pin the main CPU simulation loop to Efficiency cores when running from a TTY.
- **`sim_video.c`**:
  - Added `#if defined (HAVE_ZLIB_NG)` branch in `vid_version()` for `zlib-ng` version reporting.
- **`slirp_glue/sim_slirp.c`** (`sim_slirp_open`):
  - Clamped the transmit wakeup doorbell UDP port to unprivileged ports `1024..65534`, incremented `rnd_val` on each retry, and bounded retries (`1024`) with clean `sim_slirp_close()` fallback so `ATTACH <dev> NAT:` never enters an infinite `EACCES`/`EADDRINUSE` bind loop on non-root hosts.

## 2. Shared PDP-11 / VAX Device Headers (1 file)
- **`PDP11/pdp11_uqssp.h`**:
  - Added `#if defined (MIPS_MACH_ISIS)` `#define UQ_ADDR 0x3FFFFFFE` for KDM70 XMI 30-bit physical addressing on `isis` (`KN5800`).
- *Note*: `PDP11/pdp11_rq.c`, `PDP11/pdp11_tq.c`, `PDP11/pdp11_vh.c`, `PDP11/pdp11_xq.c`, and `PDP11/pdp11_xq.h` are **unmodified** upstream files, reused on `mipsfair` (`KN210`) and `isis` (`KN5800`) via `-I MIPS/kn210 -DVM_VAX` and `MIPS/kn210/vax_defs.h`.

## 3. Build System & Packaging (4 files)
- **`makefile`**:
  - Added `miata` (`alpha`, including `${ALPHAD}/alpha_jit.c` and `ALPHA_JIT_ENABLE`), `clipper` (`alpha/clipper`, including `${ALPHAD}/alpha_jit.c` and `ALPHA_JIT_ENABLE`), `alcor` (`alpha/alcor`, including `${ALPHAD}/alpha_jit.c` and `ALPHA_JIT_ENABLE`), MIPS targets (`ds5900`, `3maxplus`, `3min`, `maxine`, `3max`, `pmax`, `mipsmate`, `mipsfair`, `isis` including `PDP11/pdp11_tq.c` & `MIPS/kn5800/kn5800_xna.c`, `news5000`, `ip22`, `mips`) including `${MIPSD}/mips_jit.c` and `MIPS_JIT_ENABLE`, and SPARC `sun4u` targets (`ultra1`, `ultra1e`, `ultra2`, `ultra5`, `blade100`, `blade150`, `sparc`) including `${SPARCD}/sparc_jit.c` and `SPARC_JIT_ENABLE` plus `NETWORK_USEFUL` / `VIDEO_USEFUL` wiring.
  - `KN210_OPT = ${DS5900_OPT} -I ${KN210D} -I ${PDP11D} -DVM_VAX`.
- **`cmake/simh-simulators.cmake`**, **`cmake/simh-packaging.cmake`**, **`cmake/simgen/packaging.py`**:
  - Updated `alpha` -> `miata` (`alpha/miata`) target registration.

## 4. Repository Metadata (2 files)
- **`.gitignore`**: Added Alpha/MIPS firmware build & test artifact ignores.
- **`LICENSE.txt`**: Added clean-room `BSD-3-Clause` attribution for `alpha/`, `MIPS/`, and `sparc/`, plus SPARC/Oracle trademark & clean-room firmware notice.

## Rebasing Checklist
```sh
git diff --stat upstream/master -- ':!MIPS' ':!alpha' ':!sparc' ':!x86' ':!UPSTREAM_CHANGES.md'
```
Only the 10 files listed above should appear.

### `makefile` (SGI IP22 / IP24 target)
- Added `ip22` to `NETWORK_USEFUL` and `VIDEO_USEFUL` match lines.
- Added `IP22D`, `MIPS_IP22_CORE`, `IP22` (including `ip22_newport.c`), `ip22 : ${BIN}ip22${EXE}` (`-DMIPS_MACH_IP22 -DMIPS_BIG_ENDIAN`), and added `ip22` to the `mips :` aggregate target.

- `makefile`: Added `DEC3000D`, `DEC3000`, `DEC3000_OPT`, and `dec3000` build target for DEC 3000 (`BIN/dec3000`).
