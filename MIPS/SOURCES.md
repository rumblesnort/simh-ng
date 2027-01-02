<!--
  Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
  SPDX-License-Identifier: BSD-3-Clause
-->
# DEC MIPS (R4400) & DECsystem 5900/260 (KN05) Clean-Room Sources

All source files, definitions, REX PROM firmware, assembler tooling, and tests under `MIPS/` and `MIPS/kn05/` are authored clean-room from published Digital Equipment Corporation (DEC), MIPS Technologies, Zilog, NCR/Symbios, and Dallas Semiconductor hardware manuals and architecture reference specifications (with the NCR 53C94 state machine in `mips_asc.c` adapted from upstream SIMH's MIT-licensed `VAX/vax4xx_rz94.c`). No DEC/Compaq/HP binary KN05/KN03 PROM firmware images were copied or disassembled into these sources.

## Primary Reference Works Cited in Source Comments

1. **`[R4400UM]` — _MIPS R4000 Microprocessor User's Manual_, Second Edition**
   - Author: Joe Heinrich (MIPS Technologies, Inc. / Silicon Graphics)
   - Publisher: Prentice Hall PTR, 1994 (ISBN `0-13-105925-4` / `978-0131059252`)
   - Cited Sections:
     - **Ch. 2–3**: MIPS-III 64-bit integer ISA, 32-bit sign-extension rules, branch delay slots, branch-likely nullification, `LL`/`SC` & `LLD`/`SCD`, unaligned loads/stores (`LDL`/`LDR`/`LWL`/`LWR`/`SDL`/`SDR`/`SWL`/`SWR`) reporting the exact unaligned effective address in `CP0_BADVADDR` and raising store exceptions (`TLBS`/`Mod`) on unaligned stores
     - **Ch. 4–5**: CP0 registers (`Index`, `Random`, `EntryLo0`/`1`, `Context`, `PageMask`, `Wired`, `BadVAddr`, `Count`/`Compare`, `EntryHi`, `Status`, `Cause`, `EPC`, `PRId`, `Config`, `XContext`, `ErrorEPC`), 48-entry paired TLB, exception vectors (`BEV=1` `0xBFC00200`..`0xBFC00380`, `BEV=0` `0x80000000`..`0x80000180`), `ERET`
     - **Ch. 6–7**: CP1 Floating-Point Unit (`FR=0`/`FR=1` register modes, `FIR`, `FCSR` rounding & condition bit `C`, `.S`/`.D`/`.W`/`.L` operations)

2. **`[TCFW]` — _TURBOchannel Firmware Specification_**
   - Digital Equipment Corporation, TRI/ADD Program (DEC Order No. `EK-TCDEV-DK-004`, Version 2C, September 1991)
   - Cited Sections:
     - **Ch. 3**: Option Module ROM header (`TCF0` magic `0x30464354`)
     - **Ch. 4**: Standard REX console commands (`boot`, `cnfg`, `printenv`, `setenv`, `go`, `halt`) and `argc`/`argv`/`magic`/`callvec` handoff
     - **Ch. 5**: System Module Callback Routines (`struct callback` offsets `0x00..0xAC`: `memcpy`..`bootinit`/`bootread`/`bootwrite`, `getsysid`, `getbitmap`, `gettcinfo`, `slot_address`)

3. **`[TCHW]` — _TURBOchannel Hardware Specification_**
   - Digital Equipment Corporation (DEC Order No. `EK-369AA-OD-006` / `-007A`)
   - Cited Sections:
     - Physical 8 MB TURBOchannel slot layout (Slots 0–2 option space `0x1E000000..0x1F7FFFFF`, Slot 3 system module `0x1F800000..0x1FFFFFFF`)

4. **`[KN05SYS]` — _DECstation/DECsystem 5000 Model 200 Series Maintenance Guide_ (`EK-PM38C-MG-002`), _DECstation 5000 Model 240 Hardware Installation Guide_ (`EK-PM38A-IN-001`), and _DECsystem 5900 CPU System Manual / Owner's Guide / Service Guide_ (`EK-D590A-SM`, `EK-D590A-OG`, `EK-D590A-PS`)**
   - Digital Equipment Corporation
   - Cited Sections:
     - 3MAX+ (KN03/KN05) 480 MB physical memory map (`0x00000000..0x1DFFFFFF`)
     - IOASIC (`0x1F840000`: DMA pointer `pa << 3`, 4 KB page chaining, `SCSI_SCR`/`SDR0`/`SDR1` `0x1B0..0x1D0`, SCC TX/RX DMA `0x030..0x060`, `SSR`/`SIR`/`SIMR` `0x100..0x120`, write-0-to-clear `SIR`)
     - ESAR (`0x1F880000`), MCR (`0x1FD00000`), KN05 MBCSR/MBINT (`0x1FF00000`/`0x1FF80000`)
     - CPU hardware interrupt routing (`IP2`=IOASIC, `IP3`=RTC, `IP7`=R4400 `Count`/`Compare`)

5. **`[Z8530]` — _Zilog Z8530 / Z85C30 Serial Communications Controller (SCC) Technical Manual_**
   - Zilog, Inc.
   - Cited Sections:
     - `WR0..WR15` / `RR0..RR15` register file, interrupt arbitration (`RR3`), and 3MAX+ bits `[15:8]` byte-lane wiring

6. **`[NCR53C94]` — _NCR 53C94 / 53C95 / 53C96 Advanced SCSI Controller Data Manual_**
   - NCR Microelectronics / Symbios Logic
   - Cited Sections:
     - 16-register interface, 16-byte FIFO, DMA/PIO initiator command sequences

7. **`[DS1287]` — _Dallas Semiconductor DS1287 / Motorola MC146818 Real-Time Clock Data Sheet_**
   - Dallas Semiconductor / Motorola
   - Cited Sections:
     - Time/date registers, Reg A `UIP` & `RS` periodic rate (`32768 >> (RS-1)` Hz), Reg B `PIE`, Reg C read-to-clear `IRQF`/`PF`, Reg D `VRT`, 50-byte NVRAM

## Upstream SIMH Base Code (MIT-style License)

- **Open SIMH V4.1-0** (`VAX/vax4xx_rz94.c`, `VAX/vax_rzdev.h`, `sim_scsi.c`, `sim_scsi.h`; Copyright (c) 2019, Matt Burke) — adaptation base for `MIPS/mips_asc.c` and `MIPS/mips_rzdev.h`.
- **Open SIMH V4.1-0** (`PDP11/pdp11_rq.c`, `PDP11/pdp11_tq.c`, `PDP11/pdp11_xq.c`, `PDP11/pdp11_vh.c`, `PDP11/pdp11_uqssp.h`, `PDP11/pdp11_mscp.h`; Copyright (c) 2002-2022, Robert M Supnik, David T. Hittner, John A. Dundas III) — Q-bus UQSSP/MSCP, TMSCP (`TQ`), DELQA (`XQ`), and DHQ11 (`VH`) controllers reused unmodified on `mipsfair` (`KN210`/`KN220`) via `MIPS/kn210/vax_defs.h` and `MIPS/kn210/kn210_qbus_defs.h`.
- **Open SIMH V4.1-0** (`stub/`; Copyright (c) 2020, Lars Brinkhoff) — initial simulator skeleton structure.

## Open-Source OS Hardware Cross-References (Factual Register/Bitmask Verification Only — No Code Copied)

1. **`[NETBSD]` — NetBSD/pmax (NetBSD 10.x / 11.x, BSD-2-Clause / BSD-3-Clause)**
   - Referenced files/concepts: `sys/arch/pmax/include/kn03.h`, `kn05.h`, `dec_prom.h`, `sys/arch/pmax/tc/asc_ioasic.c`, `sys/dev/tc/ioasicreg.h`.
   - Verified facts: KN03/KN05 physical memory map, TURBOchannel 8 MB slot layout, DEC REX `struct callback` vector offsets (`0x00..0xAC`) and `DEC_REX_MAGIC` (`0x30464354`), `DS_3MAXPLUS` (`0x04`) `getsysid` encoding, and IOASIC SCSI/SCC DMA conventions.

2. **`[LINUX-DEC]` — Linux/MIPS DECstation Port (Linux 6.x, GPL-2.0)**
   - Referenced via public documentation summaries of `arch/mips/include/asm/dec/ioasic_addrs.h`, `ioasic_ints.h`, `kn03.h`, and `drivers/scsi/dec_esp.c`.
   - Verified facts (hardware register offsets and bit positions only — **no GPL source code copied or translated**): `IO_REG_SCSI_SCR = 0x1B0`, `IO_REG_SCSI_SDR0 = 0x1C0`, `IO_REG_SCSI_SDR1 = 0x1D0`, `IO_SSR_LANCE_DMA_EN = 1<<16`, `IO_SSR_SCSI_DMA_EN = 1<<17`, `IO_SSR_SCSI_DMA_DIR = 1<<18`, `IO_SSR_SCC0A_TX_DMA_EN = 1<<31`, `KN03_IO_INR_ASC = 9`, `KN03_IO_INR_LANCE = 8`, `KN03_IO_INR_SCC0 = 6`, `KN03_IO_INR_SCC1 = 7`, `KN03_CPU_INR_CASCADE = 2`, `KN03_CPU_INR_RTC = 3`, and `pa << 3` IOASIC DMA pointer scaling.

## Guest Operating System Regression Targets (Black-Box Testing Only)

- **ULTRIX V4.5 (Rev. 47) RISC** (`3MAX+/Ultrix_RISC_4.5.img`, mounted read-only) — black-box boot, networking, and persistence regression target across `ds5900`/`3maxplus` and `mipsfair` (`KN210` DECsystem 5400).
- **NetBSD 11.1/pmax** (`3MAX+/NetBSD-11.1-pmax.iso`) — black-box boot and networking regression target across `ds5900`, `3maxplus` (R3000/R4400), `3min` (R3000/R4000), `maxine` (R3000/R4000), `3max` (R3000), `pmax` (R2000), and `mipsmate` (R3000).
- **[AM7990]**: AMD *Am7990 Local Area Network Controller for Ethernet (LANCE)* Data Sheet.
- **[DC7061]**: Digital Equipment Corporation, *DC7061 SII SCSI Interface Chip Specification*.
- **[DC7085]**: Digital Equipment Corporation, *DC7085 / DZ11 Asynchronous Serial Multiplexer Technical Manual*.
- **[CQBIC]**: Digital Equipment Corporation, *CQBIC (CVAX Q22-bus Interface Chip) Technical Manual*.
- **[CVAXSSC]**: Digital Equipment Corporation, *CVAX System Support Chip (DC339) User's Guide*.
- **[UQSSP]**: Digital Equipment Corporation, *UQSSP / MSCP Storage Architecture Reference Manual*.
- **[XMI]**: Digital Equipment Corporation, *XMI (eXtended Memory Interconnect) Architecture Specification* (`XDEV`, `XBER` W1C error summary bit 31 & `XBER_NRST` bit 1).
- **[VAXBI]**: Digital Equipment Corporation, *VAXBI System Architecture Reference Manual* (`BIDEV`, `BICSR` `BICSR_BROKE` bit 12 W1C & `BICSR_NRST` bit 10, 16 BI nodes × 8 KB, `xbib` DWMBA/B BIIC `0x00010107`, `DEBNI` `0x00010118`).
- **[KDM70]**: Digital Equipment Corporation, *KDM70 XMI Storage Controller User's Guide*.
- **[DEMNA]**: Digital Equipment Corporation, *DEMNA (XMI) / DEBNI (VAXBI) XNA Ethernet Adapter Port Architecture* (`XPST`, `XPD1`/`XPD2` MAC & interrupt-coalescing completion counter, `XPUD`, `XPC`, `XPPD`, `XPP`, 1 KB Port Data Block, 9×104B CMD/TX ring, 64×16B RX ring + 4-byte FCS; `kn5800_xna.c`).
- **[DEC-TCFW]**: Digital Equipment Corporation, *TURBOchannel Firmware Specification* (REX callback vector table `0x00..0xB0`, including `0x94` reserved, `0x9C` `halt`, `0xA4` `gettcinfo`, `0xA8` `execute_cmd`, `0xAC` `rex`).
- **[BT459]**: Brooktree *Bt459 135 MHz Monolithic CMOS 256x24 Color Palette RAMDAC* Data Sheet.
- **[BT455]**: Brooktree *Bt455 16-Color Palette RAMDAC* Data Sheet.
- **[BT431]**: Brooktree *Bt431 Monolithic 64x64 Cursor Generator* Data Sheet.
- **[LK201]**: Digital Equipment Corporation, *LK201 Keyboard Programmer's Reference Manual* (EK-LK201-PM-001).
- **[VSXXX]**: Digital Equipment Corporation, *VSXXX-AA / VSXXX-GA Mouse Technical Specification*.
- **[PMAG]**: Digital Equipment Corporation, *PMAG-AA/BA/B-BA/JA Framebuffer Functional Specifications*.
- **[AM79C30]**: AMD *Am79C30A Digital Subscriber Controller (DECaudio)* Data Sheet.
- **[R3000UM]**: Gerry Kane & Joe Heinrich, *MIPS RISC Architecture* (Prentice Hall, 1992) — R2000/R3000 MIPS-I CP0/TLB reference.
- **[KN01SYS]**: Digital Equipment Corporation, *DECstation 3100/2100 (KN01 / PMAX) Functional Specification*.
- **[KN02SYS]**: Digital Equipment Corporation, *DECstation 5000/200 & DECsystem 5200 (KN02 / 3MAX) System Manual*.
- **[KN02BASYS]**: Digital Equipment Corporation, *DECstation 5000/120, /125, /133, /150 (KN02-BA/KN04-BA / 3MIN) System Manual*.
- **[KN02CASYS]**: Digital Equipment Corporation, *Personal DECstation 5000/20, /25, /33, /50 (KN02-CA/KN04-CA / MAXINE) System Manual*.
- **[PMADAA]** / **[PMAAZ]**: Digital Equipment Corporation, *PMAD-AA TURBOchannel Ethernet* and *PMAZ-AA TURBOchannel SCSI-2* Module Functional Specifications.
- **[DC503]** / **[BT478]**: Digital Equipment Corporation *DC503 Programmable Cursor Chip* and Brooktree *Bt478 RAMDAC* Data Sheets (`KN01` `pm0`).
- **[IMSG332]** / **[I82077AA]**: INMOS *IMS G332 Colour Video Controller* and Intel *82077AA Floppy Controller* Data Sheets (`MAXINE`).
- **[TMSCP]** / **[DELQA]** / **[DHQ11]**: Digital Equipment Corporation *UQSSP/TMSCP Tape (`TQ`)*, *DELQA (`XQ`)*, and *DHQ11 (`VH`)* Q-bus Technical Manuals (`KN210`).
- **[NS16550A]**: National Semiconductor *PC16550D Universal Asynchronous Receiver/Transmitter with FIFOs* Datasheet (`magnum` `MSER` 4-port ISA card, `0x2A0..0x2BF`, `1.8432 MHz`).
- **[ITU-V250]**: ITU-T Recommendation *V.250 — Serial Asynchronous Automatic Dialling and Control* (`USR56K` virtual modem AT parser).
- **[PNP-SER10A]**: Microsoft/Hayes *Plug and Play External COM Device Specification*, Version 1.0a (`DTR=1` + `RTS 0->1` PnP ID frame).
- **[USR-AT]**: U.S. Robotics *56K FAX EXT / Courier V.Everything AT Command Reference* (`ATI0..ATI7`, `AT+FCLASS`, `AT+MS`, `AT&F1`).
- **[KN210SYS]**: Digital Equipment Corporation, *DECsystem 5400 (KN210 / MIPSfair) Q-bus System Manual*.
- **[KN220SYS]**: Digital Equipment Corporation, *DECsystem 5500 (KN220 / MIPSfair-2) Q-bus System Manual*.
- **[KN230SYS]**: Digital Equipment Corporation, *DECsystem 5100 (KN230 / MIPSmate) System Manual*.
- **[KN5800SYS]**: Digital Equipment Corporation, *DECsystem 5800 Series (KN5800 / Isis) XMI/VAXBI SMP System Manual* (`kn5800_io.c` XMI Node 8 `DEMNA` + Node 11 `XBI`/`vaxbi11` `DEBNI` `xna0`, `CAUSE_IP2`/IACK `0x54` device/console/XNA interrupt routing matching `kn5800_splm[5]=0xF801`, `CAUSE_IP3` `hardclock`, and `rex_rex` warm reboot).
- **[NEWS5000]**: Sony Corporation, *NEWS NWS-5000 Series Hardware Architecture* (R4400 Big-Endian, APbus, Z85230 ESCC, MK48T02 RTC/NVRAM, IDROM).
- **[SPIFI3]**: Hewlett-Packard, *SPIFI3-SE (1TV3-0302) SCSI-2 Protocol Controller* & Sony *CXD8403Q DMAC3* Architecture.
- **[DP83932]**: National Semiconductor, *DP83932B SONIC (Systems-Oriented Network Interface Controller)* Data Sheet (`news_sonic.c`, `magnum_sonic.c`).
- **[G364]**: INMOS *IMS G364 Colour Video Controller* Data Sheet — 256-entry CLUT, boot/control/VBlank IRQ registers, and 64×64×2bpp hardware cursor (`magnum_g364.c`).
- **[BT484]**: Brooktree *Bt484/Bt485 170 MHz Monolithic CMOS True-Color RAMDAC* Data Sheet — indexed palette, CR0..CR3 pixel/cursor control, and 64×64 hardware cursor (`magnum_vxl.c`).
- **[I8042]**: IBM / Intel *8042 Universal Peripheral Interface (PS/2 Keyboard & Auxiliary Mouse Controller)* Specification — dual-channel keyboard/mouse FIFOs, Set 2 scancodes, and 3-byte PS/2 mouse packets (`magnum_io.c`).
- **[NETBSD-NEWS]**: NetBSD 11.1 `newsmips` (`news5000.c`, `apbus.c`, `zsc_ap.c`, `mkclock_ap.c`, `dmac3.c`, `spifi.c`, `if_sn_ap.c`, `if_sn.c`, `xafb.c`, `kb_ap.c`, `ms_ap.c`) — factual register, `bootinfo`, `xafb` VRAM/RAMDAC, scancode, and 3-byte mouse packet cross-reference.
- **[NEWSOS421]**: Sony *NEWS-OS 4.2.1R* (`vmunix_50`, `scsi_spifi.c`, `xa`/`fbprobe`) — factual cross-reference.
- **[BRICEONK-NEWS]**: Brice Onken, *Sony NEWS / NEWS-OS preservation & setup documentation* (`https://github.com/briceonk/news-os/`) — NWS-3400/5000 hardware, ROM monitor `bo scsi(,60)` boot conventions, and NEWS-OS 4.2.1RD / 6.x release lineage.
- **[SGI-IP22]** / **[SGI-MC]** / **[SGI-HPC3]** / **[SGI-ARCS]**: Silicon Graphics, Inc., *Indy / Indigo2 / Challenge S (IP22 / IP24) Hardware Architecture*, *MC / IMC (Indy Memory Controller) Specification*, *HPC3 (High-Performance Peripheral Controller 3) Specification*, and *ARCS (Advanced RISC Computing) Firmware Specification* (`SPB 0x53435241`, `FirmwareVector`, SGI Volume Header `0x0BE5A941`).
- **[SGI-XFS]**: Silicon Graphics, Inc., *XFS Filesystem Structure Specification* (superblock magic `0x58465342`, `IN` dinodes, dir2 shortform/block/leaf `XD2B`/`XD2D`, BMBT inline & `BMAP` B+tree extents — used by clean-room `MIPS/ip22/firmware/ip22_arcs.S`).
- **[WD33C93B]**: Western Digital *WD33C93B SCSI-2 Bus Interface Controller* Data Sheet.
- **[SEEQ8003]**: SEEQ Technology *8003 / 80C03 Ethernet Data Link Controller* Data Sheet.
- **[DS1286]**: Dallas Semiconductor *DS1286 Watchdog Timekeeper* Data Sheet.
- **[NETBSD-SGI]**: NetBSD 11.1 `sgimips` (`ip22.c`, `imcreg.h`, `hpcreg.h`, `int2reg.h`, `iocreg.h`, `arcbios.h`, `wdsc.c`, `if_sq.c`) — factual register offsets, bitmasks, and ARCS ABI verification only; no code copied.
- **[IRIX65]**: SGI *IRIX 6.5.22* (`sashARCS`) — black-box boot testing only.
- **[ARC]**: Advanced RISC Computing Specification, Version 1.2 (1992) — SystemParameterBlock (`0x80001000`), FirmwareVector table (`0..36`), MemoryDescriptor, ConfigurationComponent (SCSI disk/CD-ROM, `PS2 MOUSE`, `PCAT_ENHANCED`, `*G364`), Jazz NVRAM environment block (`0x0BFC..0x0FFF`, `Checksum2`), FAT16/COFF `0x0166` `OSLOADER.EXE` boot, and ARC display status contracts (`magnum_arc.S`, `magnum_io.c`).
- **[R4030]**: MIPS *R4030 / RC4030 System Controller (Jazz)* Architecture — local I/O map (`PA 0x80000000`), DMA translation table & 8-channel DMA registers (`0x100..0x1FF`), interrupt source/mask (`0x0040`/`0x0048`), and interval timer (`0x0228`/`0x0230`).
- **[NS16550A]**: National Semiconductor *PC16550D Universal Asynchronous Receiver/Transmitter* Data Sheet — COM1/COM2 UART registers (`magnum_io.c`).
- **[NETBSD-ARC]**: NetBSD `arc` (`sys/arch/arc/jazz/`) — factual register/offset cross-reference only; no code copied.
- **[SIMH-HOSTFS]**: `simh-ng` Clean-Room Firmware `HOSTFS` Specification (`HOSTFS_FIRMWARE_SPEC.md`) — target-endian 4-register MMIO doorbell (`MAGIC=0x48463031` `'HF01'`, `REQ_PA_LO`, `REQ_PA_HI`, `DOORBELL/STATUS`) and 64-byte `HOSTFS_REQ` descriptor (`MIPS/mips_hostfs.{h,c}`), mapped into unused board MMIO slots:
  - `kn05` / `ds5900` (`3MAX+`): `PA 0x1FBF0000` (unused gap inside Slot 3 system module between SCSI `0x1FB00000..0x1FB3FFFF` and Boot ROM `0x1FC00000`).
  - `ip22`: `PA 0x1FBF0000` (unused gap below Boot PROM `0x1FC00000` and above HPC3/INT2/IOC `0x1FB80000..0x1FBDFFFF`).
  - `news5000`: `PA 0x1FBF0000` (unused gap below Boot PROM `0x1FC00000` and above APbus/local I/O).
  - `magnum`: `PA 0x8000E000` (`MAGNUM_HOSTFS_OFF = 0xE000` inside wired 128 KB R4030 local I/O window `VA 0xE0000000 -> PA 0x80000000`, unused page right below LED `0xF000`).
- **[SGI-NEWPORT]**: Silicon Graphics, Inc., *Newport (NG1 / XL) REX3 / VC2 / XMAP9 / CMAP Graphics Hardware Specification* (`MIPS/ip22/ip22_newport.c`).
- **[LINUX-SGI]**: Linux/MIPS SGI IP22 hardware documentation summaries (register offsets and bit definitions only — no GPL code copied).
- **[SGI-HAL2]**: Silicon Graphics, Inc., *HAL2 Audio Subsystem Specification* (48 kHz stereo PCM DMA via HPC3 PBUS, `MIPS/ip22/ip22_hal2.h`).
- **[SGI-MIDI]**: Silicon Graphics, Inc., *Indy/Indigo2 Serial MIDI Port Specification* (`MIPS/ip22/ip22_midi.h`).
- **[MIDI-1.0]**: MIDI Manufacturers Association, *MIDI 1.0 Detailed Specification*.
- **[COREMIDI]**: Apple Inc., *CoreMIDI Framework Reference* (macOS host MIDI bridge in `MIPS/ip22/ip22_midi.h`).
- **[SGI-EFS]**: Silicon Graphics, Inc., *Extent File System (EFS) On-Disk Format Reference*.
- **[MC146818]**: Motorola, *MC146818 / MC146818A Real-Time Clock Plus RAM Data Sheet*.
- **[KN02-AA]**: Digital Equipment Corporation, *DECstation 5000/200 (KN02-AA) System Architecture Reference*.
- **[ULTRIX45]**: Digital Equipment Corporation, *ULTRIX V4.5 (RISC)* — black-box boot, device probing, and networking regression target only.
- **[RFC1057]**: Sun Microsystems, *RPC: Remote Procedure Call Protocol Specification Version 2* (`MIPS/mips_nfsd.{h,c}`).
- **[RFC1014]**: Sun Microsystems, *XDR: External Data Representation Standard* (`MIPS/mips_nfsd.{h,c}`).
- **[RFC4506]**: M. Eisler, *XDR: External Data Representation Standard (updated)* (`MIPS/mips_nfsd.{h,c}`).
- **[RFC1094]**: Sun Microsystems, *NFS: Network File System Protocol Specification Version 2* (incl. Appendix A: *Mount Protocol Specification v1*, `MIPS/mips_nfsd.{h,c}`).
- **[RFC1833]**: R. Srinivasan, *Binding Protocols for ONC RPC Version 2 (Portmap v2)* (`MIPS/mips_nfsd.{h,c}`).

## Additional Clean-Room Component Entries

- **`MIPS/mips_nfsd.{h,c}`**: Clean-room Tier 2 in-simulator SLiRP UDP NFSv2 / MOUNT v1–v2 / Portmap v2 responder on `10.0.2.2` backed by `HOSTFS` (`[RFC1057]`, `[RFC1014]`, `[RFC4506]`, `[RFC1094]`, `[RFC1833]`).
- **`MIPS/ip22/ip22_newport.c`**: SGI Indy/Indigo2 Newport (NG1 / XL) REX3/VC2/XMAP9/CMAP 24-bit/8-bit graphics controller (`[SGI-NEWPORT]`, `[SGI-IP22]`).
- **`MIPS/ip22/ip22_hal2.h`**: SGI IP22 HAL2 48 kHz audio subsystem & WAV/SDL2 output (`[SGI-HAL2]`, `[SGI-HPC3]`).
- **`MIPS/ip22/ip22_midi.h`**: SGI IP22 serial MIDI bridge supporting loopback, file, and macOS CoreMIDI (`[SGI-MIDI]`, `[MIDI-1.0]`, `[COREMIDI]`).
- **`MIPS/magnum/magnum_sound.c`**: MIPS Magnum R4000 Jazz audio controller (`MIPSSND.SYS`, `[R4030]`).
- **`MIPS/mips_periph.c`**: Shared MIPS peripheral registration and helper routines (`[R4400UM]`, `[KN05SYS]`).
- **`MIPS/mips_jit.c`**: Clean-room ARM64 dynamic binary translator for MIPS-I/III with portable C fallback (`[R4400UM]`, `[R3000UM]`).
- **`MIPS/mips_macos_menu.m`**: Native macOS AppKit menu bar and PNG screenshot export helper (`SIM_VID_RESIZABLE` SDL2 integration).
- **`MIPS/simh_blkio.{h,c}`**: Architecture-neutral Layer 1 threaded block/tape host I/O core with lock-free atomic pending/done tracking and Windows `OVERLAPPED` / `FlushFileBuffers` support (`MENUCONFIG_DIST_SPEC.md` §3.6).
- **`MIPS/simh_zblk.{h,c}`**: Architecture-neutral `SIMH-ZBLK` v1 (`SMHZBLK1`) growable 64 KiB sparse compressed disk and variable-record framed tape container over standard `zlib` `Z_BEST_SPEED` (`[RFC1950]`, `[RFC1951]`, `[SSC-2]`, `MENUCONFIG_DIST_SPEC.md` §3.6).
- **`MIPS/mips_storage.{h,c}`**: MIPS shared `SIMH-ZBLK` SCSI attach/detach/command adapter and `FB-030` neutral era-appropriate storage identity preset table (`PERIPHERAL_IDENTITY_CATALOG.md` §§2.1 & 2.3, `[SBC-3]` §5.21, `[SSC-2]`).

## SGI Origin 200 (`IP27` / *Speedo*) Clean-Room References

- **`[R10KUM]`** — *MIPS R10000 Microprocessor User's Manual*, Version 2.0 (MIPS Technologies / SGI). Used for MIPS IV ISA (`MOVZ`, `MOVN`, `MOVCI`, `PREF`, `COP1X`, `RECIP`, `RSQRT`, `FCC[0..7]`), `PRId` (`R10000` `0x0926`, `R12000` `0x0E23`), `FCR0`/`FIR`, `CP0_FRAMEMASK` (reg 21), 64-entry paired TLB, and 44-bit `XKPHYS` decoding.
- **`[ORIGIN200]`** — *SGI Origin 200 Server Owner's Guide & Technical Report* (Silicon Graphics). Used for single-node SN0 topology, `Hub`/`Bridge`/`IOC3`/`ISP1040B` layout, and memory sizing (`128 MB–4 GB`).
- **`[SGI-SN0]`** — *SGI Origin 2000 / SN0 Hub & Bridge ASIC Programmer's Guides*. Used for `Hub` PI/MD/II registers (`0x92000000_00000000`), `XKPHYS` sub-regions (`IO`/`MSPEC`/`HSPEC`), `Bridge` widget (`0xC002`), big-endian PCI byte/halfword lane swizzle contract, DMA ATEs / direct window (`0x80000000`), and `KLCONFIG`/`GDA` headers.
- **`[ISP1040]`** — *QLogic ISP1040B PCI-to-UltraSCSI Controller Technical Manual*. Used for RISC mailbox commands and Request/Response Queue IOCB layout in `MIPS/ip27/ip27_isp.c` (clean-room architectural sibling of `simh-alpha/alpha/alpha_isp1020.c`, BSD-3-Clause).
- **`[IOC3]`** — *SGI IOC3 PCI SuperIO Technical Reference* (`10A9:0003`, dual `NS16550A` UARTs, `M48T35` RTC/NVRAM, `ef0` Ethernet register skeleton).
- **`[ARCS64]`** — *SGI ARCS / 64-Bit Firmware Specification* (`SPB` `0x53435241`, 64-bit vector table, SGI Volume Header `0x0BE5A941`, ELF64 loader contract in `MIPS/ip27/firmware/ip27_prom.S`).
- **`[OPENBSD-SGI]`** — OpenBSD `arch/sgi` (`xbow`, `ioc`, `qlw`, `ip27_machdep`) — factual register offsets only; zero code copied.
