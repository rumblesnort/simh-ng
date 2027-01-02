# Dual Intel Pentium Pro 200 / 440FX (`x86`) Clean-Room Sources

All simulator C/header sources under `x86/` (`x86_defs.h`, `x86_caps.h`, `x86_jit.h`, `x86_jit.c`, `x86_cpu.c`, `x86_chipset.c`, `x86_vga.c`, `x86_ne2000.c`, `x86_rtl8139.c`, `x86_mser.c`, `x86_sb16.c`, `x86_hostfs.c`, `x86_sys.c`) are authored clean-room under the **BSD 3-Clause** license (`Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)`) from published Intel, IBM, S3, VESA, National Semiconductor, Realtek, Creative, and ATA/ATAPI hardware manuals and specifications. No proprietary BIOS binaries or GPL/LGPL source code (such as QEMU, Bochs, SeaBIOS, or Linux kernel sources) were copied or translated into this repository.

## 1. Primary Vendor Manuals & Standards Cited in Source Comments

1. **`[INTEL-SDM]` — _Intel 64 and IA-32 Architectures Software Developer's Manual_ (Vols. 1, 2A–2C, 3A–3C)**
   - Intel Corporation (Order Nos. `253665`, `253666`, `253667`, `253668`)
   - Used for: IA-32 instruction decoding, idempotent `0x66`/`0x67` prefixes, ALU/flag semantics, `BT`/`BTS`/`BTR`/`BTC` memory bit-index addressing, `CMPXCHG`/`CMPXCHG8B`/`XADD`/`MOVZX`/`MOVSX`/`SHLD`/`SHRD`/`BSF`/`BSR`, `MOV r32, Sreg`/`SLDT`/`STR`/`SMSW` P6 zero-extension, x87 FPU (`0xD8`–`0xDF`), 32-bit paging (`#PF` error codes, A/D bits, 4 MB PSE, `CR0.WP`), implicit supervisor privilege for IDT/GDT/LDT/TSS/Ring-0 stack delivery (Vol. 3 §4.6), protected-mode segmentation (including hidden descriptor cache retention across `CR0.PE=1`, Vol. 3A §3.4.3 & §9.9.1), expand-down descriptors, call/interrupt/trap gates, `#NP`/`#GP`/`#UD`/`#NM`/`#DE`/`#BR` exception delivery, `MOV SS`/`POP SS`/`STI` 1-instruction IRQ shadow (Vol. 3 §6.8.3), and Virtual-8086 mode with TSS I/O Permission Bitmap (Vol. 3 Ch. 20).

2. **`[PPRO-DM]` — _Pentium Pro Family Developer's Manual_ (Vols. 1–3)**
   - Intel Corporation (Order Nos. `242690`, `242691`, `242692`, 1996)
   - Used for: P6 Family 6 / Model 1 / Stepping 9 (`0x00000619`) CPUID leaves 0–2 (`"GenuineIntel"`, 1 MB unified L2 cache descriptor `0x44`), `RDTSC`, `CMOVcc`, `RDMSR`/`WRMSR` (`IA32_TSC`, `IA32_APIC_BASE`, `MTRRCAP`, `MTRR_DEF_TYPE`), and local APIC (`0xFEE00000`) INIT/SIPI startup protocol.

3. **`[MP14]` — _Intel MultiProcessor Specification, Version 1.4_**
   - Intel Corporation (Order No. `242016-006`, May 1997)
   - Used for: Local APIC / IOAPIC (`0xFEC00000`) register layout and Dual Pentium Pro BSP/AP startup handoff.

4. **`[440FX]` — _Intel 440FX PCIset: 82441FX PMC and 82442FX DBX Datasheet_**
   - Intel Corporation (Order No. `290549-001`, May 1996)
   - Used for: PCI Configuration Space Mechanism #1 (`0x0CF8`/`0x0CFC`), Host Bridge (`8086:1237`) config layout, and PAM/SMRAM register semantics.

5. **`[PIIX3]` — _Intel 82371SB PCI ISA IDE Xcelerator (PIIX3) Datasheet_**
   - Intel Corporation (Order No. `290550-002`, April 1997)
   - Used for: PCI-to-ISA bridge (`8086:7000`), dual-channel PCI IDE (`8086:7010`, writable PCI Command register `0x04`, 16-byte I/O BAR4 BMIBA `0x20`, `IDETIM` `0x40` decode enable), PIRQ route registers (`0x60`–`0x63`), ELCR (`0x4D0`/`0x4D1`), and ISA reset control (`0x0CF9`).

6. **`[IBM-PCAT]` — _IBM Personal Computer AT Technical Reference_**
   - IBM Corporation (Part No. `1502494` / `6280070`, 1984–1986)
   - Used for: Cascaded Intel 8259A PIC (`0x20`/`0x21`, `0xA0`/`0xA1`, strict ISR priority and non-specific/specific EOI), Intel 8254 PIT (`0x40`–`0x43`, unified monotonic 1.193182 MHz live counter latching phase-locked to 200 MHz `RDTSC` and Channel 2 `OUT2` gating via Port `0x61` bits 0/5), Motorola MC146818 RTC/CMOS (`0x70`/`0x71`, BCD/binary time, extended RAM bytes `0x15`–`0x18`, `0x30`–`0x35`), Port 92h Fast A20, and 16-bit AT BIOS `INT 13h`/`INT 15h` (including `AH=87h` Move Block)/`INT 16h`/`INT 1Ah` data conventions.

7. **`[8237A]` — _Intel 8237A High Performance Programmable DMA Controller Datasheet_**
   - Intel Corporation (Order No. `231466`)
   - Used for: Dual cascaded 8237A DMA channels (`0x00`–`0x0F`, `0xC0`–`0xDF`) and DMA page registers (`0x80`–`0x8F`).

8. **`[82077AA]` — _Intel 82077AA CHMOS Single-Chip Floppy Disk Controller Datasheet_**
   - Intel Corporation (Order No. `290166-007`)
   - Used for: FDC registers (`0x3F2`–`0x3F7`), MSR/DOR/DIR, 4-drive reset `SENSE INTERRUPT` queue (`0xC0`–`0xC3`), `DUMPREG` (`0x0E`), `PERPENDICULAR` (`0x12`), `LOCK`/`UNLOCK` (`0x14`), `VERSION` (`0x10`), and `READ ID` (`0x0A`) status reporting required by Windows 95 `HSFLOP.PDR`.

9. **`[IBM-VGA]` & `[IBM-PS2]` — _IBM Personal System/2 and Personal Computer BIOS Interface Technical Reference_ & _VGA Technical Reference_**
   - IBM Corporation (Part Nos. `68X2341`, `S68X-2270`)
   - Used for: VGA CRTC/Sequencer/Graphics Controller/Attribute Controller/DAC registers (`0x3C0`–`0x3DF`), CRTC hardware text-mode start address (`CR0C`/`CR0D`), 4-plane Read/Write modes 0–3, 80×25 text mode (`0xB8000`), Mode 12h/13h/6Ah, i8042 PS/2 keyboard/auxiliary controller (`0x60`/`0x64`, IRQ 1 / IRQ 12), and `INT 15h AH=C2h` PS/2 pointing-device BIOS interface (`x86/BIOS/isr/int15_at.asm`).

10. **`[S3-TRIO64VP]` — _S3 Trio64V+ Integrated Graphics/Video Accelerator Databook_**
    - S3 Incorporated (Document `DB014-B`, 1995)
    - Used for: PCI Vendor/Device ID (`5333:8811`, Rev `0x40`), 64 MB BAR0 layout (LFB at `BAR0 + 0`, New MMIO at `BAR0 + 16 MB`), extended Sequencer registers (`SR08`–`SR1F`), CRTC identification & register locks (`CR2D`–`CR30`, `CR31`, `CR35`, `CR36`, `CR38`, `CR39`, `CR45`–`CR4F` 64×64 hardware cursor, `CR50`, `CR51`, `CR53`, `CR58`, `CR59`/`CR5A`, `CR5D`, `CR5E`, `CR67`, `CR6A`), and the 8514/A Enhanced 2D Graphics Engine (I/O `0x42E8`–`0xE2EA`, Legacy MMIO `0xA0000`–`0xAFFFF`, New MMIO packed registers `0x8100`–`0x814A`, 16 ROP mixes, scissor clipping, Line/RectFill/BitBlt/PatBlt/CPU-to-Screen `PIX_TRANS`).

11. **`[VBE20]` — _VESA BIOS Extension (VBE) Core Functions Standard, Version 2.0_**
    - Video Electronics Standards Association (VESA), November 1994
    - Used for: `INT 10h AX=4F00h`–`4F05h` controller/mode info structures and mode switching (`x86/BIOS/isr/int10_video_svga.asm`) supporting 4:3, 16:9, and 16:10 / Retina XDR modes up to `2560×1600` at 4/8/16/32 bpp.
    - **Clean-room note on VBE Dispi ports (`0x01CE`/`0x01CF`)**: The 16-bit index/data register numbers (`0x01CE`/`0x01CF`, indices `0..9`, ID `0xB0C5`) in `x86/x86_vga.c` and `x86/BIOS/isr/int10_video_svga.asm` are clean-room hardware-interface constants only (no LGPL Bochs/QEMU source code was copied or adapted). Standard VGA Mode `6Ah` (`800×600×4bpp` planar) and S3 Trio64V+ CRTC geometry registers operate independently of `0x01CE`/`0x01CF`; the 16-bit-only Dispi interface provides a clean virtual mode-set backplane for VBE 2.0 `INT 10h AX=4F02h` high-resolution linear framebuffer modes (`1024×768`, `1920×1080`) without colliding with 8-bit ATI Mach32 probes.

12. **`[ATA2]` & `[SFF8020I]` — _ANSI X3.279-1996 (ATA-2)_ & _SFF-8020i ATAPI CD-ROM Specification (Rev. 2.6)_**
    - ANSI / Small Form Factor Committee
    - Used for: Primary/Secondary IDE PIO taskfile (`0x1F0`–`0x1F7`, `0x3F6`, `0x170`–`0x177`, `0x376`), `RECALIBRATE` (`0x10`), `READ VERIFY SECTORS` (`0x40`), `SEEK` (`0x70`), `EXECUTE DEVICE DIAGNOSTIC` (`0x90`), per-drive reset/diagnostic signature latching (`0x0000`/`0xEB14`), `READ/WRITE MULTIPLE` (`0xC4`/`0xC5`), `SET MULTIPLE MODE` (`0xC6`), power/cache commands (`0xE0`–`0xE7`, `0xEA`), `IDENTIFY DEVICE` (`0xEC`), `IDENTIFY PACKET DEVICE` (`0xA1`), `ATAPI DEVICE RESET` (`0x08`), and `PACKET` (`0xA0`) SCSI/MMC CD-ROM commands including `READ(12)` (`0xA8`) and `PREVENT/ALLOW MEDIUM REMOVAL` (`0x1E`).

13. **`[EDD]` & `[ELTORITO]` — _Phoenix / T13 Enhanced Disk Drive (EDD) Specification (Rev. 1.1 / 3.0)_ & _Phoenix / IBM "El Torito" Bootable CD-ROM Format Specification (Version 1.0, Jan 1995)_**
    - Phoenix Technologies / IBM / T13 Technical Committee
    - Used for: Extended LBA `INT 13h` (`AH=41h`–`48h`, `AH=4Bh`), Disk Address Packet (`DAP`), Boot Record Volume Descriptor (LBA 17), Boot Catalog validation, No-Emulation and Floppy-Emulation (read-only write-protected `DL=0x00`) CD-ROM booting (`x86/BIOS/bios.asm`, `x86/BIOS/isr/int13_disk.asm`).

14. **`[ACPI]` — _Advanced Configuration and Power Interface (ACPI) Specification (System Address Map / `INT 15h AX=E820h`)_**
    - Intel / Microsoft / Toshiba (Rev. 1.0–6.x)
    - Used for: `INT 15h AX=E820h` `'SMAP'` 20-byte Address Range Descriptor enumeration (`x86/BIOS/isr/int15_at.asm`).

15. **`[DP8390]` — _National Semiconductor DP8390D/NS32490D NIC Network Interface Controller Datasheet_**
    - National Semiconductor Corporation (Novell NE2000 ISA/PCI Ethernet at `0x300`, IRQ 10)
    - Used for: DP8390 ring buffer, remote DMA (`0x310`), page 0–2 registers, and `sim_ether` SLiRP `nat:` packet TX/RX (`x86/x86_ne2000.c`).

16. **`[NS16550]` — _National Semiconductor PC16550D Universal Asynchronous Receiver/Transmitter Datasheet_**
    - National Semiconductor Corporation
    - Used for: 4× COM1–COM4 UARTs (`0x3F8`, `0x2F8`, `0x3E8`, `0x2E8`), `THRE` TX interrupt reporting (`IIR = 0xC2`, §8.6.2), and Hayes/USRobotics AT modem emulation (`x86/x86_chipset.c`).

17. **`[SB16-HW]` — _Sound Blaster Series Hardware Programming Guide_**
    - Creative Technology Ltd. (1996)
    - Used for: Sound Blaster 16 ISA I/O registers (`0x220`–`0x22F`, OPL3 stub `0x388`–`0x38B`), CT1745 Mixer (`0x224`/`0x225`, IRQ/DMA setup `0x80`/`0x81`, IRQ status `0x82`), DSP v4.05 commands (`0x14`/`0x1C`/`0x40`–`0x42`/`0x48`/`0xB0`–`0xCF`/`0xD0`–`0xDA`/`0xE0`–`0xE8`/`0xF2`/`0xF3`), 8-bit/16-bit DMA playback on ISA DMA1 Ch 1 / DMA2 Ch 5, and IRQ 5 acknowledgement (`0x22E`/`0x22F`) (`x86/x86_sb16.c`).

18. **`[RBIL]` & `[UNDOC-DOS]` — _Ralf Brown's Interrupt List (Rev. 61)_ & _Undocumented DOS (2nd ed., Schulman et al.)_**
    - Public DOS/Windows 95 system programming references
    - Used for: MS-DOS 4.0–7.1 List of Lists (`INT 21h AH=52h`, `LoL+0x16` CDS array, `LoL+0x21` `LASTDRIVE`), Swappable Data Area (`INT 21h AX=5D06h`), Current Directory Structure (`CDS`, 88 bytes), System File Table (`SFT`, 59 bytes), DOS Network Redirector interface (`INT 2Fh AX=1100h`–`112Eh`), Extended Error Information (`INT 21h AH=59h`), and Windows 95 / MS-DOS 7.1 Long File Name API (`INT 21h AX=71xxh`, `WIN32_FIND_DATA` 318-byte structure) (`x86/x86_hostfs.c`, `x86/hostfs/hostfs.asm`).

19. **`[IBM-LX]`, `[WIN95-DDK]`, & `[W95-SECR]` — _IBM OS/2 Linear Executable (LE/LX) Module Format_, _Microsoft Windows 95 DDK (`VMM.INC`, `VWIN32.INC`)_, & _Windows 95 System Programming Secrets_ (M. Pietrek, 1995)**
    - Public binary format and Windows 95 Ring-0 VxD ABI documentation
    - Used for: Clean-room ELF32-to-LE VxD linker (`x86/hostfs/mk_vxd.py`), Windows 4.00 `VxD_Desc_Block` (`DDB`) layout, `VMM` services (`Get_DDB` `0x00010146`, `Hook_V86_Int_Chain` `0x00010041`), `Client_Reg_Struc` register frame, and `VWIN32_Int21Dispatch` (`0x002A0010`) Win32 service table hook (`x86/hostfs/hostfs_vxd.asm`, `x86/x86_hostfs.c`).

20. **`[PECOFF]` & `[NT-IO]` — _Microsoft PE/COFF Specification_ & _Windows NT/2000 I/O Manager ABI_**
    - Public PE32 executable/relocation format and NT kernel-mode driver ABI documentation (`ntoskrnl.exe` base exports shared across NT 4.0, Windows 2000, Windows XP x86, and Windows Server 2003 x86)
    - Used for: Clean-room ELF32-to-PE32 `IMAGE_SUBSYSTEM_NATIVE` driver linker (`x86/hostfs/mk_sys.py`), `hostfs.sys` (`x86/hostfs/hostfs_sys.asm`), and flat `HOSTFS_CMD_NT` (`0x06`) doorbell protocol (`x86/x86_hostfs.c`).

21. **`[RTL8139C]` — _Realtek RTL8139C(L) Single-Chip Fast Ethernet Controller Datasheet (Rev. 1.4)_ & _93C46 Microwire Serial EEPROM Specification_**
    - Realtek Semiconductor Corp. (2002)
    - Used for: Optional PCI Fast Ethernet adapter (`RL`, PCI `00:03.0`, Vendor/Device `10EC:8139`, Rev `0x10`, 256-byte I/O BAR0, IRQ 11), 4× TX DMA descriptors (`TSD0`–`TSD3`, `TSAD0`–`TSAD3`), linear RX DMA ring (`RBSTART`, `CAPR`, `CBR`, `RCR`, IEEE 802.3 FCS), `HWVERID` (`0x74000000`), MII link status registers, and 93C46 bit-bang serial EEPROM (`0x50`) (`x86/x86_rtl8139.c`).

22. **`[OX16PCI954]`, `[NS16550A]`, `[ITU-V250]`, `[PNP-SER10A]`, & `[USR-AT]` — _Oxford Semiconductor OX16PCI954 Quad UART Datasheet_, _National Semiconductor NS16550A Datasheet_, _ITU-T V.250_, _Microsoft/Hayes External COM Device PnP Spec 1.0a_, & _U.S. Robotics 56K External Modem AT Command Reference_**
    - Used for: Clean-room 4-port PCI 16550A multiport serial expansion card (`MSER`, PCI `00:04.0`, Vendor/Device `1415:9501`, Class `07:00:02`, Rev `0x01`, 32-byte I/O `BAR0` for 4× 8-byte UART banks at 1.8432 MHz / 115,200 bps max DTE, 32-byte I/O `BAR1` Global Interrupt Status `GIS` at `+0x00`, shared level-triggered `INTA#`), plus 4× default-attached clean-room U.S. Robotics 56K FAX EXT virtual modems with Serial PnP 1.0a `RTS 0->1` identification and `ATDT LOOP0..3` sibling loopback (`x86/x86_mser.c`, `x86/drivers/ox16pci954.inf`).

23. **`[PCI-BIOS21]` — _PCI BIOS Specification, Revision 2.1_**
    - PCI Special Interest Group (PCI-SIG), August 26, 1994
    - Used for: Clean-room real-mode PCI BIOS 2.1 `INT 1Ah AH=B1h` Mechanism #1 services (`AL=01h` Installation Check, `AL=02h` Find PCI Device, `AL=03h` Find PCI Class Code, `AL=08h`–`0Dh` Configuration Space Byte/Word/Dword Read/Write via `0xCF8`/`0xCFC`) in `x86/BIOS/isr/int1a_rtc.asm`.

24. **`[RFC1950]`, `[RFC1951]`, & `[SSC-2]` — _ZLIB v3.3_, _DEFLATE v1.3_, & _INCITS 380-2003 SCSI Stream Commands - 2_**
    - Used for: Layer 1 `simh_blkio.{h,c}` threaded block/tape I/O core and `simh_zblk.{h,c}` `SMHZBLK1` v1 sparse 64 KiB compressed disk + variable-record framed tape containers (`MENUCONFIG_DIST_SPEC.md` §3.6), `DEMAND_DRIVEN_PERIPHERAL_SLEEP_SPEC.md` (`FB-029`, `x86/x86_sleep.h`), and authentic 1996–2000 PC IDE/ATAPI identity presets (`PERIPHERAL_IDENTITY_CATALOG.md` §2.4, `FB-030`, `SET IDE0..3 MODEL=<preset>`).

25. **`[SYM53C875]`, `[SPC-3]`, & `[SBC-2]` — _Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual_, _INCITS 408-2005 SCSI Primary Commands - 3_, & _INCITS 405-2005 SCSI Block Commands - 2_**
    - Used for: Architecture-neutral Layer 2 `x86/simh_proto_scsi.{h,c}` (1996–2000 PC SCSI presets `pc_scsi_4g`/`pc_scsi_9g`/`pc_scsi_18g`/`XM6201`/`DDS3`/`DDS4`/`DLT7000`, `SNPC-` deterministic serials), Layer 3 `x86/simh_hba_53c8xx.{h,c}` (`53C875` SCRIPTS engine), and optional Intel PR440FX `SYM` PCI UltraSCSI HBA (`1000:000F`, disabled by default, dynamic `SET SYM SLOT=0:<dev>`, `x86/x86_sym.c`) + `FB-025` dynamic `SET MSER SLOT=0:<dev>` (`x86/x86_mser.c`, `x86/x86_chipset.c`).

## 2. Vendored Permissive BIOS (`x86/BIOS/`, MIT License)

- **Origin**: Vendored from MIT-licensed `b-dmitry1/BIOS` (`Copyright (c) 2025 b-dmitry1`, license preserved verbatim in `x86/BIOS/LICENSE`). Unused upstream FPGA hardware drivers (`chipselect`, `spi`, `pll`, `cache`, `compact_fpga_*`, `usb`, `sdcard`, `hdd_hyper`) and `_make.bat` were pruned in favor of a clean-room BSD-3-Clause `x86/BIOS/Makefile` (`NASM -f bin -Werror`, exact 65,536-byte assertion).
- **Local clean-room additions under `x86/BIOS/`** (marked `"Modified for simh-ng"`, BSD-3-Clause / MIT compatible):
  - `bios.asm`: `empty_slave_hw_int` PIC EOI for IRQ 8–15, `int76_hdd` IDE completion flag, IDE/ATAPI/El Torito boot integration, clean-room 2 KB VGA Option ROM header at `0xC0000` (`55 AA 04`, `'PCIR'` `5333:8811` per PCI Local Bus Spec §6.3.3.1, `C000:0010 -> F000:int10` trampoline), and safe `"No bootable device found."` / `INT 18h` fallback.
  - `data/biosdata.asm`: 635 KB conventional RAM reservation for El Torito / FDC bounce / EBDA MP 1.4 (`0x9FC00`), standard PC/AT `0x1E..0x3E` keyboard ring buffer, PS/2 mouse callback fields, and `0x082F` equipment word with x87 FPU bit set (`[IBM-PCAT]`).
  - `isr/int08_timer.asm`, `isr/int09_keyboard.asm`, `isr/int19.asm`, `isr/traps.asm`: midnight rollover flag `1`, `0x50`-byte ASCII table bounds check + Ctrl translation, clean `INT 19h` reboot, and safe `INT 03h`/`04h`/`05h` `IRET` handlers (`[IBM-PCAT]`).
  - `isr/int10_video_setmode.asm` & `isr/int10_video_svga.asm`: VGA Mode `6Ah` (`800×600×4bpp`), 64-entry EGA/VGA DAC palette initialization, and clean-room VBE 2.0 (`INT 10h AH=4Fh`: `4F00h`–`4F09h`) up to `2560×1600`.
  - `isr/int13_disk.asm`: Extended LBA `INT 13h` (`AH=41h`–`48h`, `AH=4Bh`) (`[EDD]`) and ATAPI/El Torito CD-ROM boot support with read-only floppy-emulation write-protect (`[ELTORITO]`).
  - `isr/int15_at.asm`: Extended memory queries (`AH=87h` Move Block, `AH=88h`, conformant `AX=E801h` + ACPI `AX=E820h` `'SMAP'` memory map backed by CMOS `0x34`/`0x35`), System Configuration table (`AH=C0h`, feature byte `0xE4` indicating PS/2 pointing device), APM CPU idle (`AX=5305h`), and IBM PS/2 mouse BIOS (`AH=C2h`, subfunctions `00h`–`07h`, `INT 74h`).
  - `isr/int1a_rtc.asm`: RTC date/time read/write (`AH=02h`–`05h`) and PCI BIOS (`AX=B101h`–`B10Dh`).

## 3. Permissive BSD/MIT Hardware Cross-References (Factual Verification Only — No Code Copied)

- **FreeBSD / NetBSD `i386` drivers** (BSD-2-Clause / BSD-3-Clause): factual verification of PIIX3/440FX PCI config offsets, DP8390/NE2000 ring-buffer edge cases, and 82077AA FDC reset sequences; no code copied.

## 4. Black-Box Guest OS Test Targets

- **IBM PC-DOS 2000** (boot, `FOO.EXE`, real-mode & ARM64 JIT verification)
- **Microsoft Windows 95 OSR 2.5 (`win95c_osr25.iso`, Version 4.00.1111)** (end-to-end Phase 1 + Phase 2 clean install, 800×600 Super VGA desktop, PS/2 mouse, NE2000 SLiRP `nat:` TCP/IP `ping`, clean reboot & shutdown)

## AMD Opteron K8 (`FB-018`) & ACPI 2.0c References

- **`[AMD64-APM]`** — *AMD64 Architecture Programmer's Manual, Volumes 1–5* (`24592`, `24593`, `24594`, `26568`, `26569`): Long Mode (`EFER.LME`/`LMA`/`NXE`/`SCE`), 4-level PML4/PDPT/PD/PT paging (4 KB / 2 MB / 1 GB), `REX` prefix, `R8–R15`, `RIP`-relative addressing, `SYSCALL`/`SYSRET`, `SWAPGS`, `FS.base`/`GS.base` MSRs, `FXSAVE`/`FXRSTOR`, `MXCSR`, MMX/SSE/SSE2.
- **`[AMD-K8-BKDG]`** — *BIOS and Kernel Developer's Guide for AMD Athlon 64 and AMD Opteron Processors* (`26094`): K8 Integrated Northbridge PCI functions `0..3` (`00:18.0..3`, `1022:1100..1103`).
- **`[AMD-8111]`** — *AMD-8111 HyperTransport I/O Hub Data Sheet* (`24674`): LPC/ISA bridge (`1022:7468`), Ultra-ATA/133 IDE (`1022:7469`), ACPI controller (`1022:746B`), `PM1a_STS`/`PM1a_EN`/`PM1a_CNT` (`\_S5` soft power-off), 24-bit `PM_TMR` (`3.579545 MHz`).
- **`[AMD-8131]`** — *AMD-8131 HyperTransport PCI-X Tunnel Data Sheet* (`24637`): PCI-X tunnel (`1022:7450`).
- **`[ACPI20]`** — *Advanced Configuration and Power Interface Specification, Revision 2.0c*: `RSDP` v2 (`0xE0000`), `RSDT`, `XSDT`, `FACP`/`FADT` rev 3, `APIC`/`MADT`, `SRAT`, and clean-room AML `DSDT` (`\_S5`, `\_SB.PCI0._PRT`).
