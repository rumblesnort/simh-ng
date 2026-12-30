# DEC Alpha Clean-Room PALcode & Firmware Sources (`dec3000`, `alcor`, `miata`, `clipper`)

All assembly source files, definitions, simulator hardware models, and tooling under `alpha/` (including `alpha/PALcode/`, `alpha/dec3000/firmware/`, `alpha/alcor/firmware/`, `alpha/miata/firmware/`, and `alpha/clipper/firmware/`) are authored clean-room from published Digital Equipment Corporation (DEC), Compaq, and Digital Press hardware manuals and architecture reference specifications. No Compaq/HP binary PALcode or firmware images were copied or disassembled into these sources.

## 1. Primary Vendor Manuals & Standards Cited in Source Comments

1. **`[AARM3]` — _Alpha Architecture Reference Manual_, Third Edition**
   - Authors: Richard L. Sites & Richard T. Witek
   - Publisher: Digital Press / Butterworth-Heinemann, 1998 (DEC Order No. `EY-T132E-DP`, ISBN `1-55558-202-8`) *(also Second Edition, 1995, ISBN `1-55558-098-X`)*
   - Cited Sections:
     - **Part I — Common Architecture**:
       - Ch. 3: Instruction Formats & Opcodes (pp. 3-1..3-18)
       - Ch. 4: Instruction Descriptions (pp. 4-1..4-135; BWX Byte/Word extensions)
       - Ch. 6: PALcode Common Architecture & PALcode Switching (`CALL_PAL`, `SWPPAL`, `CSERVE`, `HALT`, `DRAINA`, `CFLUSH`, `IMB`, `WTINT`)
     - **Part II-A — OpenVMS Alpha Software**:
       - Ch. 2–5: Processor Status (`PS`), Stack Swapping (`KSP`/`ESP`/`SSP`/`USP`), SCB Vectors, AST Delivery, Software Interrupts (`SIRR`/`SISR`), 3-level 8KB Virtual Address Translation, `CHM*`, `REI`, `PROBER`/`PROBEW`, `INSQ*`/`REMQ*`, `LDQP`/`STQP`, `AMOVRR`/`AMOVRM`, Privileged `MFPR_*`/`MTPR_*`
     - **Part II-B — Tru64 UNIX (DEC OSF/1) Alpha Software**:
       - Ch. 1–3: UNIX Processor Status (`PS<3:0>`), HWPCB layout, Exception & Interrupt Entry Vectors (`wrent`: `entInt`, `entArith`, `entMM`, `entIF`, `entUna`, `entSys`), Kernel Global Pointer (`wrkgp`), System Calls (`syscall`/`retsys`), Trap Return (`rti`/`urti`), Context Switch (`swpctx`), Thread Unique (`rdunique`/`wrunique`), KSEG (`0xFFFFFC00_00000000`) & Page Tables (`wrvptptr`)
     - **Part III — Console Interface to Operating System Software**:
       - **Ch. 26**: Console Interface Architecture — **Sec. 26.1** HWRPB (`0x2000` / VA `0x10000000`, Per-CPU Slot, `MEMDSC`, `CTB` Format 4 serial `ctb_term_type=2` and graphics `ctb_term_type=3` + `ctb_turboslot` PCI bus/slot encoding at `+0xF0`, `CRB`, `DSRDB`), **Sec. 26.2** Console Callback Routines (`GETC`, `PUTS`, `OPEN`, `CLOSE`, `READ`, `WRITE`, `GET_ENV`, `SET_ENV`, `RESET_ENV`, `SAVE_ENV`, `DISPATCH`), **Sec. 26.3** Disk/CD Bootstrap & Bootblock Format (512-byte sector 0 quadword checksum `sum(q[0..62]) == q[63]`)

2. **`[EV5HRM]` — _Alpha 21164 / 21164A Microprocessor Hardware Reference Manual_**
   - DEC Order No. `EC-QAEQB-TE` / `EC-Q9Z1B-TE` / `EC-QP99A-TE` (Digital Equipment Corporation, Semiconductor Engineering)
   - Cited Sections:
     - **Ch. 2**: Instruction Set Extensions & PALcode Instructions (`HW_MFPR` `0x19`, `HW_LD` `0x1B`, `HW_MTPR` `0x1D`, `HW_REI` `0x1E`, `HW_ST` `0x1F`)
     - **Ch. 5**: Internal Processor Registers (IPRs) & PALcode Architecture:
       - Sec. 5.1: IBox IPRs (`ISR 0x100`, `ITB_TAG`, `ITB_PTE`, `ITB_ASN`, `ITB_IA`, `ITB_IAP`, `ITB_IS`, `SIRR`, `ASTRR`, `ASTEN`, `EXC_ADDR 0x10B`, `EXC_SUM 0x10C`, `EXC_MASK`, `PAL_BASE 0x10E`, `ICM`, `IPL`, `INTID`, `IFAULT_VA_FORM`, `IVPTBR`, `HWINT_CLR`, `SL_XMIT`, `SL_RCV`, `ICSR 0x118`)
       - Sec. 5.2: MBox IPRs (`DTB_ASN 0x200`, `DTB_CM`, `DTB_TAG`, `DTB_PTE`, `DTB_PTE_TEMP`, `MM_STAT`, `VA`, `VA_FORM`, `MVPTBR`, `DTB_IAP`, `DTB_IA`, `DTB_IS`, `ALT_MODE`, `CC`, `CC_CTL`, `MCSR`)
       - Sec. 5.3: PALcode Shadow Registers (`R8..R14`, `R25` when `ICSR[SDE]=1`), `PALTEMP0..PALTEMP23` (`0x140..0x157`), and Hardware PAL Entry Offsets (`0x0000` Reset .. `0x0580` FDIS, `0x2000` CALL_PAL privileged, `0x3000` CALL_PAL unprivileged)

3. **`[PALSDG]` — _PALcode for Alpha Microprocessors System Design Guide_**
   - DEC Order No. `EC-QFGLC-TE` (May 1996, Digital Equipment Corporation)
   - Cited Sections:
     - Ch. 2–4: SROM-to-PALcode power-up initialization (`R16..R21` = `a0..a5` handoff: CPU ID, memory size, cycle time in ps, SROM signature, active mask, sysctx)
     - Ch. 5–7: PALcode initialization, TLB miss refill flows (KSEG superpage & 3-level virtual page table walk), interrupt prioritization, `SWPPAL` state transition protocol

4. **`[AAHBK3]` — _Alpha Architecture Handbook_, Version 3**
   - DEC Order No. `EC-QD2KB-TE` (October 1996, Digital Equipment Corporation) *(also Version 2 `EC-QD2KA-TE`)*
   - Cited Sections: Instruction encoding tables, `CALL_PAL` opcode table (`0x00..0x3F` privileged, `0x80..0xBF` unprivileged), EV56 `BWX` extension bitfields (`AMASK`)

5. **`[PYXIS]` — _21174 Core Logic Chip Technical Reference Manual_ & _DIGITAL Personal WorkStation a-Series / au-Series (Miata) Technical Summary_**
   - DEC Order No. `EK-ALMIA-UI` / `21174` Pyxis Core Logic Documentation
   - Cited Sections:
     - 40-bit Physical I/O Map (`0x80_0000_0000..0x8B_FFFF_FFFF`: Sparse Mem/IO, Dense Mem, Pyxis CSRs `0x87_4000_0000`, MCR `0x87_5000_0000`, PCI DMA Windows `0x87_6000_0000`, Interrupt CSRs `0x87_A000_0000`, BWX Linear PCI/IO/CFG `0x88..0x8B`)
     - Miata PCI bus topology (`Intel 82378ZB` SIO PCI0 slot 7, `DEC 21152` P2P PCI0->PCI1, `DEC 21143` Tulip PCI1 slot 7, `QLogic ISP1020` SCSI PCI1 slot 8)
     - Legacy ISA console/system peripherals (`NS16550A` COM1 `0x3F8`, `MC146818` RTC `0x70`, Dual `8259A` PIC `0x20`/`0xA0`, `8254` PIT `0x40`)


6. **`[NTALPHA]` — _Windows NT Alpha AXP Calling Standard_ & Windows NT 4.0 DDK Architecture Definitions (`ntalpha.h`)**
   - Cited Sections: NT `CALL_PAL` opcodes (`0x00..0x3F` privileged, `0x80..0xBF` unprivileged), 32-level `IRQL` (`0..31`), 2-level 8 KB page tables with 4-byte `HARDWARE_PTE`s, `KSEG0` (`0xFFFFFFFF80000000`), `IVPTBR`/`MVPTBR` (`0xFFFFFFFFC0000000`).

7. **`[ARC12]` — _Advanced RISC Computing (ARC) Specification_, Version 1.2 (ACE Consortium, 1992)**
   - Cited Sections: System Parameter Block (`SPB` `"ARCS"` at `0x80001000`), 43-entry `FirmwareVector`, `MEMORY_DESCRIPTOR` types, Component Tree (`GetPeer`, `GetChild`, `GetParent`, `GetComponent`, `GetConfigurationData`), Environment Variables, Console/Block/Filesystem I/O, `Load`/`Invoke`/`Execute`.

8. **`[PECOFF]` — _Microsoft Portable Executable and Common Object File Format Specification_**
   - Cited Sections: `IMAGE_FILE_MACHINE_ALPHA` (`0x0184`), PE32 (`0x010B`) & raw COFF headers, section mapping, `.reloc` base relocation types (`ABSOLUTE`, `HIGH`, `LOW`, `HIGHLOW`, `HIGHADJ`, `DIR64`).

9. **`[ISO9660]` — _ECMA-119 / ISO 9660_ & _Microsoft FAT12/FAT16 File System Specification_**
   - Cited Sections: ISO-9660 Primary Volume Descriptor (sector 16), directory records & `;1` version suffix; FAT12/FAT16 BPB, FAT cluster chains, 8.3 directory entries.

10. **`[EV4HRM]` — _DECchip 21064 / 21064A Microprocessor Hardware Reference Manual_ & _DEC 3000 300/400/500/600/700/800/900 AXP Models System Programmer's Manual_ (`dec3000`)**
    - DEC Order No. `EC-Q9Z1B-TE` (21064 HRM) / `EK-D3SYS-PM` (DEC 3000 System Programmer's Manual)
    - Used for: EV4 IPR definitions, KN15AA TURBOchannel slot map, IOASIC CSRs/DMA registers, 32-byte checksummed DEC Ethernet Station Address ROM (`ESAR`), IOASIC dual-bank GAP16 LANCE burst addressing, dual-channel TCDS (NCR 53C94) SCSI routing, SCC (`Z85C30`) serial console, Am7990 LANCE Ethernet, and `PMAGB-BA` (`SFB`/HX) 2D ASIC (`SIMPLE`/`STIPPLE`/`LINE`/`COPY`, 16 X11 ROPs, `+0x74` VBLANK interrupt enable, `Bt459` RAMDAC) framebuffer registers.

11. **`[CIA]` — _Alpha 21171 / 21172 Core Logic Chip (CIA / ALCOR) Technical Reference Manual_ & _AlphaStation 500/600 Series System Technical Summary_ (`alcor`)**
    - DEC Order No. `EC-QAEMA-TE` / `EK-AS500-TS`
    - Used for: `KN20AA` 40-bit physical I/O map, CIA/CIA-2 CSRs (`cia_cnfg`, `cia_hae_mem`/`cia_hae_io`, 3-region Sparse Mem, 2-region Sparse I/O, EV56 BWX linear PCI windows `0x88..0x8B`), DMA scatter-gather windows, PCI0/EISA topology, ISP1020 SCSI (`PCI0`), Tulip Ethernet, and legacy ISA console/FDC/8259A PIC/8254 PIT (Port `0x61`)/MC146818 RTC routing.

12. **`[EV6HRM]` — _Alpha 21264 / 21264A (EV6/EV67) Microprocessor Hardware Reference Manual_ (`clipper`)**
    - Order No. `DS-0027B-TE` (Compaq Computer Corporation)
    - Used for: EV6 IPR indices (Tables 5-1 & 5-2), `PAL_BASE`/`I_CTL`/`M_CTL`/`VA_CTL`/`CM`/`IER_CM`/`ISUM`, hardware PAL entry offsets, and EV6 PALcode (`pal_ev6_osf1.S`, `pal_ev6_vms.S`).

13. **`[TSUNAMI]` — _21272 / 21274 Core Logic Chipset (Tsunami / Typhoon) Data Sheet_ & _AlphaServer ES40/ES45 System Reference_ (`clipper`)**
    - Order No. `DS-0026A-TE` (Compaq Computer Corporation)
    - Used for: 44-bit physical address map (`0x801_8000_0000` Pchip0, `0x801_A000_0000` Cchip, `0x801_FC00_0000` PCI0 I/O, `0x801_FE00_0000` PCI0 Config), Pchip0 DMA windows, and ES40/ES45 PCI/ISA interrupt routing.

14. **`[EB164]` — _AlphaPC 164 (EB164) Motherboard Technical Reference Manual_ (`miata` `PAL_NT`)**
    - DEC Order No. `EC-QAEQB-TE` / `EC-QP99C-TE` (Digital Equipment Corporation)
    - Used for: EB164 24-bit PLD interrupt mask/pending registers at ISA I/O `0x804..0x806` (bit 4 = SIO 8259A cascade, PCI slots 1-based interrupt-line mapping), EB164 PCI Bus 0 slot layout, ARC 1980 MC146818 RTC year epoch (`CMOS[0x09] = year - 1980`), and ISA memory `0x000F0000..0x000F1FFF` 8 KB ARC NVRAM window.

15. **`[28F008SA]` — _Intel 28F008SA 8-Mbit (1M × 8) FlashFile Memory Datasheet_**
    - Intel Order No. `290429`
    - Used for: Intelligent Identifier (`0x90` -> Manufacturer `0x89`, Device `0xA2`), Read Array (`0xFF`), Read/Clear Status (`0x70`/`0x50`), Byte Program (`0x40`/`0x10`), and Block Erase (`0x20`/`0xD0`) state machine backing the EB164 ARC NVRAM window in `alpha/miata/miata_io.c`.

16. **`[IBM-VGA]` — _IBM PS/2 Video Subsystem Technical Reference_ & _S3 Trio64V+ Integrated Graphics/Video Accelerator Data Book_**
    - IBM Doc. `S68X-2308-00` / S3 Doc. `DB014-B`
    - Used for: Standard 4-plane 64 KB planar VGA Mode 12h (`640x480x16` at `0xA0000..0xAFFFF`, Write Modes 0–3, Read Modes 0–1, latches, Map Mask `SEQ[2]`, Graphics Controller `GR[0..8]`, Attribute Controller `0x3C0`/`0x3C1` flip-flop & 16-entry palette, 6-bit DAC `0x3C6..0x3C9`, and 16-bit index+data `OUTW` decomposition) in `alpha/alpha_periph.c`.

17. **`[21143-HRM]` — _Digital Semiconductor 21143 PCI/CardBus 10/100Mb/s Ethernet LAN Controller Hardware Reference Manual_**
    - DEC Order No. `EC-R2VZA-TE`
    - Used for: Perfect-filtering 16-address Setup Frame broadcast retention (`FF:FF:FF:FF:FF:FF`) and SIA Connectivity (`CSR13`/`CSR14`) NWay Auto-Negotiation Complete (`CSR5` bit 4 `LNPANC`, §4.3.6) in `alpha/alpha_tulip.c`.

18. **ONC RPC / XDR / NFSv2 / Portmap Specifications (`alpha/alpha_nfsd.{h,c}`)**
    - **`[RFC1057]`** — Sun Microsystems, *RPC: Remote Procedure Call Protocol Specification Version 2* (IETF RFC 1057, 1988)
    - **`[RFC1014]`** — Sun Microsystems, *XDR: External Data Representation Standard* (IETF RFC 1014, 1987)
    - **`[RFC4506]`** — M. Eisler, *XDR: External Data Representation Standard* (IETF RFC 4506, 2006)
    - **`[RFC1094]`** — Sun Microsystems, *NFS: Network File System Protocol Specification Version 2*, incl. Appendix A (*Mount Protocol Specification v1*) (IETF RFC 1094, 1989)
    - **`[RFC1833]`** — R. Srinivasan, *Binding Protocols for ONC RPC Version 2 (Portmap v2)* (IETF RFC 1833, 1995)
    - Used for: Clean-room in-simulator SLiRP UDP NFSv2/MOUNTv1-v2/PORTMAPv2 responder on `10.0.2.2` (`/hostfs`, `/host`, `/`) backed by `HOSTFS`, with IPv4 fragmentation/reassembly for 8 KB `READ`/`WRITE`.

19. **Clean-Room Quad PCI 16550A Serial & U.S. Robotics 56K External Modem (`alpha/alpha_mser.{h,c}`)**
    - **`[NS16550A]`** — National Semiconductor, *PC16550D / NS16550A Universal Asynchronous Receiver/Transmitter with FIFOs Datasheet*
    - **`[OX16PCI954]`** — Oxford Semiconductor, *OX16PCI954 Quad UART Data Sheet* (`0x1415:0x9501`, class `07:00:02`, 32B I/O `BAR0` & `BAR1` GIS)
    - **`[ITU-V250]`** — ITU-T Recommendation V.250, *Serial Asynchronous Automatic Dialling and Control*
    - **`[PNP-SER10A]`** — Microsoft / Hayes, *External Plug and Play Serial Device Specification 1.0a*
    - **`[USR-AT]`** — U.S. Robotics, *56K External / Courier V.Everything AT Command Reference*
    - Used for: Clean-room 4-port PCI 16550A expansion card (`MSER`) with 16-byte RX/TX FIFOs, shared `INTA#`/GIS interrupt status, and default clean-room USR56K virtual modems (`ATDT LOOP0..3` internal loopback, PnP 1.0a `USR3070` ID pulse).

## 2. Permissive BSD / MIT Hardware Cross-References

Factual register-layout and quirk cross-verification only (no code copied or adapted):
- NetBSD (`sys/arch/alpha/`) — MIT/BSD-licensed reference for KN15AA/TCDS, KN20AA/CIA, Pyxis, and Tsunami/Typhoon register offsets and interrupt maps.
- OpenBSD (`sys/arch/alpha/`) — ISC/BSD-licensed reference for TURBOchannel/CIA/Tsunami device probing and DMA edge cases.

## 3. Black-Box Guest-OS Test Targets

Used exclusively as black-box boot/install verification targets (never disassembled or copied into repository sources):
- Digital UNIX 4.0E / Tru64 UNIX, NetBSD 11.1, OpenBSD 8.0, OpenVMS Alpha V7.3 & V8.4, Debian 13 (`linux/alpha`), Windows NT 4.0 Workstation Alpha (`miata`).
