# Sun Ultra 5 (`sun4u` / UltraSPARC-IIi) Clean-Room Sources

All source files, definitions, Open Firmware PROM, assembler tooling, and tests under `sparc/` and `sparc/ultra5/` are authored clean-room from published SPARC International, Sun Microsystems, IEEE, CMD Technology, Siemens, National Semiconductor, and STMicroelectronics hardware manuals and architecture specifications. No proprietary Sun/Oracle OpenBoot PROM (OBP) binary images were copied or disassembled into these sources, and no GPL-licensed source code (such as OpenBIOS, Linux, or QEMU) was copied or translated.

**Trademarks:** SPARC is a registered trademark of SPARC International, Inc. Sun, Sun Microsystems, UltraSPARC, Ultra 5, OpenBoot, SunOS, and Solaris are trademarks or registered trademarks of Oracle America, Inc. and/or its affiliates.

## Primary Reference Works Cited in Source Comments

1. **`[SPARCV9]` — _The SPARC Architecture Manual, Version 9_**
   - SPARC International, Inc. (David L. Weaver & Tom Germond, Eds.), Prentice Hall, 1994 (ISBN `0-13-099227-5`)
   - Cited Sections:
     - **Ch. 3–5**: SPARC v9 64-bit integer model, register windows (`CWP`, `CANSAVE`, `CANRESTORE`, `OTHERWIN`, `CLEANWIN`, `WSTATE`), `PSTATE`, `CCR` (`icc`/`xcc`), `FPRS`, `TICK`, 5-level trap stack (`TL`, `TPC`, `TNPC`, `TSTATE`, `TT`, `TBA`), `DONE`/`RETRY`/`SAVED`/`RESTORED`
     - **Ch. 6 & Appendix A**: Format 1 (`CALL`), Format 2 (`SETHI`, `Bicc`, `BPcc`, `BPr`, `FBfcc`, `FBPfcc`), Format 3 (ALU, `MULX`/`UDIVX`/`SDIVX`, `MOVcc`/`MOVr`, `POPC`, `SAVE`/`RESTORE`, `Tcc`, `RD`/`WR`, `RDPR`/`WRPR`, Load/Store + `*A`, `LDSTUB`, `SWAP`, `CASA`/`CASXA`, `LDF`/`LDFSR`/`LDXFSR`/`LDDF`/`STF`/`STFSR`/`STXFSR`/`STDF`)
     - **Ch. 7**: Trap types (`TT_IAEX`, `TT_ILL_INSN`, `TT_PRIV_OP`, `TT_FP_DIS`, `TT_CLEAN_WIN`, `TT_DAEX`, `TT_MEM_ALIGN`, `TT_INT_LVL1..15`, `TT_SPILL_*`, `TT_FILL_*`, `TT_SW_TRAP`)

2. **`[US2I]` — _UltraSPARC-IIi User's Manual_**
   - Sun Microsystems, Inc. (Part No. `805-0087-01`, 1997; SME1040)
   - Cited Sections:
     - **CPU & Trap Model**: `VER` register, `TICK_CMPR`, `SOFTINT`, `RED_state` vectoring (`0x1FFF0000000`), `ASI_INTR_RECEIVE` (`0x49`), `ASI_INTR_R` (`0x7F`)
     - **MMU / TLB / TSB**: 64-entry iTLB & dTLB, `ASI_LSU_CONTROL_REG` (`0x45`), `ASI_IMMU` (`0x50`..`0x57`), `ASI_DMMU` (`0x58`..`0x5F`), `SFSR`/`SFAR`, `TSB` 8K/64K/Direct pointers, `TAG_ACCESS`/`TAG_TARGET`, `FAST_IMMU_MISS` (`0x64`), `FAST_DMMU_MISS` (`0x68`), `FAST_DMMU_PROT` (`0x6C`), `ASI_PHYS_USE_EC` (`0x14`/`0x15`)
     - **VIS 1.0**: `GSR`, `ALIGNADDR`/`FALIGNDATA`, `FZERO`/`FONE`/logical ops, 64-byte block load/store ASIs (`0x70`/`0x71`, `0xE0`/`0xE1`, `0xF0`/`0xF1`/`0xF8`/`0xF9`)
     - **Sabre Integrated PCI Controller**: PBM (`0x1FE00000000`), PCI Config (`0x1FE01000000`), PCI I/O (`0x1FE02000000`), PCI Mem (`0x1FF00000000`), IOMMU (`0x0200`..`0x0210`), IMR/ICR interrupt mapping & mondo vectors (`TT_INT_VEC = 0x60`)

3. **`[SIMBA]` — _SME2411BGA-66 Advanced PCI Bridge (APB) User's Manual_**
   - Sun Microsystems, Inc. (Part No. `805-1251-01`) — Simba (`108e:5000`) PCI-to-PCI bridges, secondary buses 1 & 2.

4. **`[PCIO]` — _STP2003QFP PCI Input Output Controller (PCIO) User's Manual_**
   - Sun Microsystems, Inc. (Part No. `802-7837-01`) — EBus2 (`108e:1000`) and Happy Meal Ethernet (`108e:1001`).

5. **`[OBP3]` — _OpenBoot 3.x Command Reference Manual_ & _Writing FCode 3.x Programs_**
   - Sun Microsystems, Inc. (Part Nos. `802-3242` / `802-5837` and `802-3239` / `802-5895`) — OpenBoot device-tree conventions, `ok` prompt commands, and `sun4u` bootpath/aliases.

6. **`[IEEE1275]` — _IEEE Std 1275-1994 Standard for Boot (Initialization Configuration) Firmware_ + _SPARC Processor Binding_ + _PCI Bus Binding_**
   - IEEE Computer Society — Client Interface (`cif_handler` in `%o4`), `finddevice`, `peer`, `child`, `parent`, `getprop`, `getproplen`, `nextprop`, `setprop`, `open`, `close`, `read`, `write`, `seek`, `claim`, `release`, `call-method`, `interpret`, `enter`, `exit`, `boot`.

7. **`[CMD646]` — _CMD Technology PCI0646 Dual Channel PCI IDE Controller Data Sheet_**
   - CMD Technology (`1095:0646` dual-channel ATA/ATAPI + Bus Master DMA).

8. **`[SAB82532]` — _Siemens SAB 82532 Enhanced Serial Communication Controller (ESCC2) User's Manual_**
   - Siemens AG (Dual-channel serial controller at EBus `0x14,400000`).

9. **`[NS16550]` — _National Semiconductor PC16550D UART & PC87317 SuperI/O Data Sheets_**
   - National Semiconductor (`su` 16550-compatible UART at EBus `0x14,3062f8`).

10. **`[M48T59]` — _STMicroelectronics M48T59 / M48T59Y Timekeeper SRAM Data Sheet_**
    - STMicroelectronics (8 KB NVRAM, `sun4u` IDPROM at `0x1FD8..0x1FF7`, BCD RTC at `0x1FF8..0x1FFF`).

11. **`[US12]` — _UltraSPARC User's Manual_ (UltraSPARC-I / UltraSPARC-II)**
    - Sun Microsystems, Inc. (Part No. `802-7220-02`) — Ultra 1 / 1E / 2 (`VER.impl` `0x10`/`0x11`, SysIO SBus bridge).

12. **`[SB100SM]` & `[SB150SM]` — _Sun Blade 100 Service Manual_ (`806-3416-10`) & _Sun Blade 150 Service Manual_ (`816-4379-10`)**
    - Sun Microsystems, Inc. — Hummingbird (`108e:a001`), ALi M1533/M5229, RIO EBus3 (`108e:1100`), ERI (`108e:1101`).

13. **`[Z8530]`, `[ALI1535]`, `[FAS366]`, `[STP2000]`, `[LANCE]` — Peripheral Data Sheets**
    - Zilog Z8530 ESCC (`zs` serial on Ultra 1/1E/2), ALi M1533/M5229 Southbridge & IDE (Blade 100/150), QLogic FAS366 / NCR 53C9X SCSI (Ultra 1/1E/2), Sun STP2000QFP SBus DMA2+ / LEDMA (`espdma`/`ledma`, Ultra 1), and AMD Am7990 Local Area Network Controller for Ethernet (`le@e,8c00000`, Ultra 1).

14. **`[ECMA119]` & `[RRIP]` — _ECMA-119 / ISO-9660_ & _IEEE P1282 Rock Ridge Interchange Protocol (Rev. 1.12)_**
    - Volume descriptors, directory records, and SUSP `NM` / `SL` / `CE` extensions implemented cleanly in SPARC v9 assembler (`ofw_fs.S`) for HSFS `boot_archive`, BSD ISO, and Linux ISO loading.

15. **`[ATYM64]` — _ATI 3D RAGE II+ / Mach64 Register Reference_**
    - ATI Technologies (`1002:4754` Mach64 PCI framebuffer BAR0/MMIO registers at `0xE0000000`, `SUNW,m64B` OFW display properties, 64×64 2-bpp hardware cursor).

16. **`[CS4231A]` — _Crystal Semiconductor CS4231A Parallel Sound Interface Data Sheet_**
    - Crystal Semiconductor / Cirrus Logic (`SUNW,CS4231@14,200000` direct/indirect registers `I0..I31`, `MODE_ID=0x8A`, `VERSION_ID=0xA0`, `FS` sample rate/format table, EBus2 DMA play/record channels `INOs 0x23/0x24`).

17. **`[G711]` — _ITU-T Recommendation G.711: Pulse Code Modulation (PCM) of Voice Frequencies_**
    - ITU-T (1988) — standard μ-law and A-law 8-bit companding decode tables used to convert Solaris `audiocs` audio samples to 16-bit linear PCM for SDL2 playback.

18. **`[RFC1057]` — _RPC: Remote Procedure Call Protocol Specification Version 2_**
    - Sun Microsystems, Inc. (June 1988) — ONC RPC v2 call/reply framing, `AUTH_NULL`/`AUTH_UNIX` cred/verf skipping, and accepted reply status codes used in `sparc/ultra5/ultra5_nfsd.inc`.

19. **`[RFC1014]` / `[RFC4506]` — _XDR: External Data Representation Standard_**
    - Sun Microsystems, Inc. (June 1987) / M. Eisler (May 2006) — big-endian 4-byte-aligned XDR primitive, string, and opaque array encoding used in `sparc/ultra5/ultra5_nfsd.inc`.

20. **`[RFC1094]` — _NFS: Network File System Protocol Specification (Version 2)_**
    - Sun Microsystems, Inc. (March 1989) — NFSv2 procedures `0..17`, status codes, 32-byte opaque filehandles, `fattr`/`sattr`, and Appendix A `MOUNT` v1 protocol used in `sparc/ultra5/ultra5_nfsd.inc`.

21. **`[RFC1833]` — _Binding Protocols for ONC RPC Version 2 (Portmap)_**
    - R. Srinivasan (August 1995) — Portmap v2 (`prog=100000`, `vers=2`, UDP port `111`) `NULL`, `GETPORT`, and `DUMP` procedures used in `sparc/ultra5/ultra5_nfsd.inc`.

22. **`[ATA4]`, `[SPC-3]`, `[SBC-2]`, `[SSC-2]` — _ATA/ATAPI-4_ (`INCITS 317-1998`), _SCSI Primary Commands - 3_ (`INCITS 408-2005`), _SCSI Block Commands - 2_ (`INCITS 405-2005`), & _SCSI Stream Commands - 2_ (`INCITS 380-2003`)**
    - Polled PIO ATA `READ SECTORS` (`0x20`), ATAPI `PACKET` (`0xA0`), and SCSI `READ(10)` (`0x28`) / `READ CAPACITY(10)` (`0x25`) implemented in `ofw_blk.S`, plus Layer 2 ATA/ATAPI (`sparc/simh_proto_ide.{h,c}`) and SCSI-2/3 disk/CD-ROM/sequential tape (`REWIND`, `READ BLOCK LIMITS`, `WRITE FILEMARKS`, `SPACE`, `FILEMARK`/`EOD` sense reporting in `sparc/simh_proto_scsi.{h,c}` & `sparc/simh_zblk.{h,c}`).

23. **`[SUNVTOC]`, `[UFS]`, `[ELF]` — _SunOS Disk Label / VTOC (`0xDABE`)_, _BSD FFS / Solaris UFS1 (`0x011954`) / UFS2 (`0x19540119`) / NetBSD FFSv2ea (`0x19012038`)_, & _System V ABI / SPARC Compliance Definition 2.4.1 (ELF32/ELF64 & Sun `a.out` `0x01030107`)_**
    - Partition table parsing, read-only filesystem traversal, and executable segment loading implemented cleanly in SPARC v9 assembler (`ofw_blk.S`, `ofw_fs.S`, `ofw_boot.S`, `ofw_devboot.S`).

24. **`[RFC1950]` & `[RFC1951]` — _ZLIB Compressed Data Format Specification v3.3_ & _DEFLATE Compressed Data Format Specification v1.3_**
    - P. Deutsch & J-L. Gailly (May 1996) — clean-room SPARC v9 canonical Huffman / LZ77 DEFLATE decompressor (`ofw_inflate.S`) supporting stored, fixed-Huffman, and dynamic-Huffman blocks for transparent Solaris `fiocompress`/`DCFS` (`'Zcmp'` v1) decompression inside `OF_IH_BOOTFS` (`ofw_bootfs.S`), plus Layer 1 `SIMH-ZBLK` (`sparc/simh_zblk.{h,c}`) sparse 64 KiB random-access disk clusters and sequential framed tape records using standard `zlib` (`Z_BEST_SPEED`, `crc32()`).

25. **`[US2E]` — _UltraSPARC-IIe User's Manual_**
    - Sun Microsystems, Inc. (Part No. `806-1398-10`, 2000) — Sun Blade 100/150 CPU core (`VER.impl = 0x13`), `STICK`/`STICK_CMPR` registers, and integrated PCI bridge topology.

26. **`[STP2002QFP]` — _STP2002QFP Fast Ethernet, Parallel, SCSI (FEPS) Data Sheet_**
    - Sun Microsystems, Inc. — Happy Meal Ethernet (`SUNW,hme`) global/ETX/ERX/MAC/MIF register model used alongside `[PCIO]` in `sparc/ultra5/ultra5_hme.c`.

27. **`[DP83840]` — _National Semiconductor DP83840 10/100 Mb/s Ethernet Physical Layer Data Sheet_**
    - National Semiconductor — MII management register interface (`BMCR`, `BMSR`, `ANAR`, `ANLPAR`) emulated for `hme0` link negotiation.

28. **`[MACH64]` — _ATI Mach64 Programmer's Guide_**
    - ATI Technologies — GUI engine, scissor registers (`SC_LEFT_RIGHT`/`SC_TOP_BOTTOM`), `SRC_OFF_PITCH`, `DST_OFF_PITCH`, `DP_SRC`, and `HOST_DATA` registers used alongside `[ATYM64]` in `sparc/ultra5/ultra5_m64.c`.

29. **`[SYM53C875]` — _Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual_**
    - Symbios Logic / LSI Logic (`1000:000F`, rev `0x04`, Ultra-Wide PCI SCSI, 4 KB on-chip SCRIPTS RAM BAR2) — Ch. 4 SCRIPTS instruction encodings (Block Move, `SELECT`/`WAIT DISCONNECT`/`WAIT RESELECT`/`SET`/`CLEAR`, Register RMW, Transfer Control, `MEMORY MOVE`, `LOAD`/`STORE`) and Ch. 5 register set & interrupt masking (`DSTAT`/`DIEN`, `SIST0..1`/`SIEN0..1`, `ISTAT`, `DMODE.MAN`, `DCNTL.COM`) used in `sparc/simh_hba_53c8xx.{h,c}` and `sparc/ultra5/ultra5_glm.c`.

29. **`[NS16550A]`, `[OX16PCI954]`, `[ITU-V250]`, `[PNP-SER10A]`, `[USR-AT]` — 4-Port PCI Serial Expansion & Virtual 56K Modem (`FB-003`)**
    - National Semiconductor PC16550D/NS16550A UART datasheet, Oxford Semiconductor OX16PCI954 Quad PCI UART datasheet (`1415:9501`, BAR0 4×8B UARTs + BAR1 GIS), ITU-T Recommendation V.250 (AT command set), External Serial Plug-and-Play Device Spec 1.0a, and U.S. Robotics 56K FAX EXT / Courier V.Everything AT reference implemented clean-room in `sparc/ultra5/ultra5_mser.c`.

29. **`[RFC768]` — _User Datagram Protocol (UDP)_**
    - J. Postel (August 1980) — IPv4 UDP datagram framing and checksum handling used by `sparc/ultra5/ultra5_nfsd.inc`.

30. **`[E450OG]` — _Sun Enterprise 450 Server Owner's Guide_**
    - Sun Microsystems, Inc. (Part No. `805-0429-12`) — Chassis layout, 1–4 UltraSPARC-II CPU modules, 16-DIMM memory banks, 10 PCI slots, 4–20 hot-plug UltraSCSI bays.

31. **`[E450SM]` — _Sun Enterprise 450 Server Service Manual_**
    - Sun Microsystems, Inc. (Part No. `805-0430-11`) — Psycho UPA-to-PCI bridge topology (`UPA_MID` `0x1f`/`0x04`/`0x06`), onboard PCIO/HME/dual-53C875 (`glm`), I2C/PCF8584 environmental bus (`envctrl` / `prtdiag`).

32. **`[PSYCHO]` — _Sun Psycho (STP2223 / `108e:8000`) UPA-to-PCI Bridge Programmer's Reference_**
    - Sun Microsystems, Inc. — Dual PBM A/B control/status, IOMMU (`0x0200..0x0210`), STC flush (`0x0218`), PCI IMR (`0x0C00..0x0DF8`), OBIO IMR (`0x1000..0x10F8`), ICR (`0x1400..0x18F8`), PCI config/IO/mem apertures, and INO mapping used in `sparc/sparc_psycho.{h,c}` and `sparc/e450/`.

33. **`[PCF8584]` — _Philips PCF8584 I2C-Bus Controller Data Sheet_**
    - Philips Semiconductors — Register interface (`S0`/`S1`/`S2`/`S3`) used for the clean-room `env_dev` stub in `sparc/e450/e450_io.c`.

34. **`[NETRAT1UG]` — _Sun Netra t1 Model 100/105 Server User's Guide_**
    - Sun Microsystems, Inc. (Part No. `806-1305`) — Hardware specifications, UltraSPARC-IIi `360`/`440 MHz`, Model 100 (`-48V DC`) vs Model 105 (`AC`), dual `HME`, dual front SCA UltraSCSI bays, 1 PCI expansion slot.

35. **`[LOMLITE]` — _Sun Netra t1 Lights Out Management (LOMlite) Administration Guide_**
    - Sun Microsystems, Inc. — `lom>` CLI commands, `#.` escape sequence, `lomstat`/`lomctl` telemetry (PSUs, fans, thermal sensor, fault/alarm LEDs, watchdog timer).

36. **`[OPENBSD-LOM]` — OpenBSD `sparc64` `lom(4)` (ISC / BSD)**
    - Factual reference for EBus `lom` command/response handshake concept (`LOM_SR_READY`/`LOM_SR_DATA_AVAIL`, telemetry indices); clean-room implementation uses simplified register indices pending full Stage 4 OS driver verification; no code copied.

## Clean-Room SPARC v9 Assembler Firmware (`sparc/ultra5/firmware/`)

- **`src/ultra5_prom.S`**, **`src/ofw_cif.S`**, **`src/ofw_tree.S`**, **`src/ofw_hostfs.S`**, **`src/ofw_blk.S`**, **`src/ofw_fs.S`**, **`src/ofw_boot.S`**, **`src/ofw_devboot.S`**, **`src/ofw_inflate.S`**, **`src/ofw_bootfs.S`**, assembled by **`tools/sparc_asm.py`** into **`build/ultra5_prom.bin`**:
  - Implements 100% pure target-architecture SPARC v9 Open Firmware across all 6 sun4u boards (`ultra1`, `ultra1e`, `ultra2`, `ultra5`, `blade100`, `blade150`) with **zero host-side C CIF dispatcher (`hcall 1`)** and **zero host-side C boot/filesystem loaders**: reset/trap table (`POR` banner, `clean_window`, `spill_*`/`fill_*`, `fast_immu_miss`/`fast_dmmu_miss`), complete IEEE 1275 CIF (`peer`, `child`, `parent`, `finddevice`, `package-to-path`, `getproplen`, `getprop`, `nextprop`, `setprop`, `claim`, `release`, `open`, `close`, `read`, `write`, `seek`, `test`, `test-method`, `set-symbol-lookup`, `canon`, `milliseconds`, `SUNW,set-trap-table`, `SUNW,itlb-load`, `SUNW,dtlb-load`, `SUNW,kmem64-*`, `interpret` incl. `host:`, `call-method` incl. MMU/memory/block and Solaris Newboot `OF_IH_BOOTFS`, `boot`/`reset-all`, `SUNW,power-off`/`exit`/`enter`), polled UART (`SAB82532` + `Z8530`) and block (`PCI0646` IDE/ATAPI + `SBus ESP/FAS`) drivers, Sun VTOC, read-only UFS1/UFS2/FFSv2ea & ISO-9660/Rock Ridge, clean-room `[RFC1950]`/`[RFC1951]` DEFLATE + `'Zcmp'` inflate, Sun `a.out`/ELF32/ELF64/Linux `HdrS`/Solaris Newboot bootloaders, and Tier 1 HostFS MMIO doorbell driver (`0x1FFF1500000`). `ultra5_prom.c` retains strictly the static `"OFWT"` board hardware device-tree serializer, thin SIMH `BOOT` wrappers, and minimal halt/TLB-diagnostic hypercalls (`hcall 2/3/4`).

## Open-Source OS & Emulator Hardware Cross-References (Factual Register/Bitmask/Device-Tree Verification Only — No Code Copied)

1. **`[NETBSD-SPARC64]` — NetBSD `sparc64` (BSD-2-Clause / BSD-3-Clause)**
   - Factual verification of Sabre/Simba/EBus2/M48T59/SAB82532 register offsets, INO assignments, and IEEE 1275 device-tree properties; no code copied.

2. **`[OPENBSD-SPARC64]` — OpenBSD `sparc64` (ISC / BSD)**
   - Factual hardware and Open Firmware property verification only; no code copied.

3. **`[FREEBSD-SPARC64]` — FreeBSD `sparc64` (BSD-2-Clause)**
   - Factual Sabre/Simba/EBus2/CMD646/HME/Mach64 OFW property verification only; no code copied.

4. **`[LINUX-SPARC64]` — Linux `arch/sparc/` (`asi.h`, `pstate.h`, `spitfire.h`, `pci_sabre.c`; GPL-2.0)**
   - Factual register offset and bitmask verification only; **no GPL source code copied or translated**.

5. **`[QEMU-SPARC64]` — QEMU (`target/sparc/`, `hw/sparc64/sun4u.c`; GPL-2.0)**
   - Factual Ultra 5 (`sun4u`) physical address map and PCI slot/bus topology cross-reference only; **no GPL source code copied or translated**.

## Guest Operating System Regression Targets (Black-Box Testing Only)

- **Solaris 8 SPARC (HW 4/01)**, **Solaris 9 U2**, **Solaris 10 U8**, **Solaris 11 11/11**
- **FreeBSD 12.4-RELEASE (`sparc64`)**, **NetBSD 11.1 (`sparc64`)**, **OpenBSD 8.0 (`sparc64`)**
- **Debian Linux (`debian-13.0.0-sparc64-NETINST.iso`, Linux 7.0.12)**

Verified via `sparc/ultra5/firmware/tests/run_regress.py` across `mac-arm64`, `linux-arm64`, and `linux-x86_64`.
