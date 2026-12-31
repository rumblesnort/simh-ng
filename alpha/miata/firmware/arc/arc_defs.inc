; arc_defs.inc: Clean-Room ARC v1.2 & Alpha PE/COFF Definitions for Miata
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; =============================================================================
; Clean-Room Sources Cited:
;   [ARC12]   Advanced RISC Computing (ARC) Specification, v1.2 (ACE, 1992)
;   [PECOFF]  Microsoft PE and COFF Specification (IMAGE_FILE_MACHINE_ALPHA)
;   [ISO9660] ECMA-119 / ISO 9660 & FAT12/FAT16 File System Specification
; =============================================================================

; -----------------------------------------------------------------------------
; KSEG0 & Physical Memory Map (4 KB ARC pages)
; -----------------------------------------------------------------------------
.equ ARC_KSEG0_BASE,    0xFFFFFFFF80000000
.equ ARC_SPB_PA,        0x001000
.equ ARC_SPB_VA,        0xFFFFFFFF80001000
.equ ARC_VEC_PA,        0x001100
.equ ARC_VEC_VA,        0xFFFFFFFF80001100
.equ ARC_PAL_PA,        0x008000
.equ ARC_FW_PA,         0x020000
.equ ARC_SCRATCH_PA,    0x048000
.equ ARC_STACK_VA,      0xFFFFFFFF8005F000
.equ ARC_FREE_PA,       0x060000

; Scratch sub-allocations (0x048000..0x057FFF)
.equ ARC_DMA_BUF_PA,    0x048000        ; 32 KB aligned DMA/block buffer
.equ ARC_FS_BUF_PA,     0x050000        ; 16 KB FS / directory / FAT buffer
.equ ARC_VARS_PA,       0x054000        ; 4 KB saved SROM & runtime state
.equ ARC_MEMDESC_PA,    0x055000        ; 4 KB MEMORY_DESCRIPTOR array
.equ ARC_ENV_PA,        0x056000        ; 4 KB environment variable table
.equ ARC_FD_PA,         0x057000        ; 4 KB file descriptor table

; Saved SROM handoff variables at ARC_VARS_PA
.equ VARS_MEMSIZE,      0x000           ; 64-bit RAM size in bytes
.equ VARS_CYCLE_PS,     0x008           ; 64-bit cycle time (ps)
.equ VARS_CPU_MODEL,    0x010           ; 64-bit model index (0..5)
.equ VARS_MEMDESC_CNT,  0x018           ; 64-bit count of MEMORY_DESCRIPTORs
.equ VARS_ENV_END,      0x020           ; 64-bit end offset in env table
.equ VARS_LOADED_BASE,  0x028           ; 64-bit last loaded image base
.equ VARS_LOADED_END,   0x030           ; 64-bit last loaded image end
.equ VARS_VGA_ROW,      0x038           ; 64-bit VGA cursor row (0..24)
.equ VARS_VGA_COL,      0x040           ; 64-bit VGA cursor col (0..79)
.equ VARS_VGA_ATTR,     0x048           ; 64-bit VGA attribute byte

; -----------------------------------------------------------------------------
; ARC v1.2 Status Codes (ARC_STATUS)
; -----------------------------------------------------------------------------
.equ ESUCCESS,          0
.equ E2BIG,             1
.equ EACCES,            2
.equ EAGAIN,            3
.equ EBADF,             4
.equ EBUSY,             5
.equ EFAULT,            6
.equ EINVAL,            7
.equ EIO,               8
.equ EISDIR,            9
.equ EMFILE,            10
.equ EMLINK,            11
.equ ENAMETOOLONG,      12
.equ ENODEV,            13
.equ ENOENT,            14
.equ ENOEXEC,           15
.equ ENOMEM,            16
.equ ENOSPC,            17
.equ ENOTDIR,           18
.equ ENOTTY,            19
.equ ENXIO,             20
.equ EROFS,             21

; -----------------------------------------------------------------------------
; ARC v1.2 MEMORY_TYPE Enum & MEMORY_DESCRIPTOR (12 bytes: Type, BasePage, PageCount)
; -----------------------------------------------------------------------------
.equ MEM_EXCEPTION,     0
.equ MEM_SPB,           1
.equ MEM_FREE,          2
.equ MEM_BAD,           3
.equ MEM_LOADED,        4
.equ MEM_FW_TEMP,       5
.equ MEM_FW_PERM,       6
.equ MEM_FREE_CONTIG,   7

.equ MD_TYPE,           0x00            ; ULONG (4B)
.equ MD_BASE_PAGE,      0x04            ; ULONG (4B) 4KB page number
.equ MD_PAGE_COUNT,     0x08            ; ULONG (4B) 4KB page count
.equ MD_SIZE,           0x0C            ; 12 bytes

; -----------------------------------------------------------------------------
; ARC v1.2 System Parameter Block (SPB) at 0xFFFFFFFF80001000
; -----------------------------------------------------------------------------
.equ SPB_SIGNATURE,     0x53435241      ; "ARCS"
.equ SPB_OFF_SIG,       0x00            ; ULONG Signature
.equ SPB_OFF_LEN,       0x04            ; ULONG Length
.equ SPB_OFF_VER,       0x08            ; USHORT Version (1)
.equ SPB_OFF_REV,       0x0A            ; USHORT Revision (2)
.equ SPB_OFF_RESTART,   0x0C            ; PVOID RestartBlock
.equ SPB_OFF_DEBUG,     0x10            ; PVOID DebugBlock
.equ SPB_OFF_GEVECTOR,  0x14            ; PVOID GEVector
.equ SPB_OFF_UTLBVEC,   0x18            ; PVOID UTLBMissVector
.equ SPB_OFF_FWVECLEN,  0x1C            ; ULONG FirmwareVectorLength (43*4 = 172)
.equ SPB_OFF_FWVEC,     0x20            ; PVOID FirmwareVector (0x80001100)
.equ SPB_OFF_PVECLEN,   0x24            ; ULONG PrivateVectorLength
.equ SPB_OFF_PVEC,      0x28            ; PVOID PrivateVector

; -----------------------------------------------------------------------------
; ARC v1.2 FirmwareVector Offsets (43 x 32-bit pointers at 0xFFFFFFFF80001100)
; -----------------------------------------------------------------------------
.equ FV_LOAD,           0x00            ; 0
.equ FV_INVOKE,         0x04            ; 1
.equ FV_EXECUTE,        0x08            ; 2
.equ FV_HALT,           0x0C            ; 3
.equ FV_POWERDOWN,      0x10            ; 4
.equ FV_RESTART,        0x14            ; 5
.equ FV_REBOOT,         0x18            ; 6
.equ FV_ENTER_INT,      0x1C            ; 7
.equ FV_GET_PEER,       0x24            ; 9
.equ FV_GET_CHILD,      0x28            ; 10
.equ FV_GET_PARENT,     0x2C            ; 11
.equ FV_GET_CFG_DATA,   0x30            ; 12
.equ FV_ADD_CHILD,      0x34            ; 13
.equ FV_DEL_COMP,       0x38            ; 14
.equ FV_GET_COMP,       0x3C            ; 15
.equ FV_SAVE_CFG,       0x40            ; 16
.equ FV_GET_SYS_ID,     0x44            ; 17
.equ FV_GET_MEM_DESC,   0x48            ; 18
.equ FV_GET_TIME,       0x50            ; 20
.equ FV_GET_REL_TIME,   0x54            ; 21
.equ FV_GET_DIR_ENT,    0x58            ; 22
.equ FV_OPEN,           0x5C            ; 23
.equ FV_CLOSE,          0x60            ; 24
.equ FV_READ,           0x64            ; 25
.equ FV_GET_READ_STAT,  0x68            ; 26
.equ FV_WRITE,          0x6C            ; 27
.equ FV_SEEK,           0x70            ; 28
.equ FV_MOUNT,          0x74            ; 29
.equ FV_GET_ENV,        0x78            ; 30
.equ FV_SET_ENV,        0x7C            ; 31
.equ FV_GET_FILE_INFO,  0x80            ; 32
.equ FV_SET_FILE_INFO,  0x84            ; 33
.equ FV_FLUSH_ALL_CACH, 0x88            ; 34

; -----------------------------------------------------------------------------
; ARC v1.2 TIME_FIELDS (16 bytes: 8 x USHORT)
; -----------------------------------------------------------------------------
.equ TF_YEAR,           0x00
.equ TF_MONTH,          0x02
.equ TF_DAY,            0x04
.equ TF_HOUR,           0x06
.equ TF_MINUTE,         0x08
.equ TF_SECOND,         0x0A
.equ TF_MILLISECOND,    0x0C
.equ TF_WEEKDAY,        0x0E

; -----------------------------------------------------------------------------
; Alpha PE/COFF Constants (IMAGE_FILE_MACHINE_ALPHA = 0x0184)
; -----------------------------------------------------------------------------
.equ IMAGE_FILE_MACHINE_ALPHA,  0x0184
.equ IMAGE_REL_BASED_ABSOLUTE,  0
.equ IMAGE_REL_BASED_HIGH,      1
.equ IMAGE_REL_BASED_LOW,       2
.equ IMAGE_REL_BASED_HIGHLOW,   3
.equ IMAGE_REL_BASED_HIGHADJ,   4
.equ IMAGE_REL_BASED_DIR64,     10

; -----------------------------------------------------------------------------
; ARC Open Modes & Seek Modes
; -----------------------------------------------------------------------------
.equ ARC_OPEN_RO,       0
.equ ARC_OPEN_WO,       1
.equ ARC_OPEN_RW,       2
.equ ARC_OPEN_CREATE,   3
.equ ARC_SEEK_SET,      0
.equ ARC_SEEK_CUR,      1
.equ ARC_SEEK_END,      2

; -----------------------------------------------------------------------------
; File Descriptor Table Entry (64 bytes per fd, 16 fds max)
; -----------------------------------------------------------------------------
.equ FD_IN_USE,         0x00            ; 8B: 0=free, 1=console, 2=raw, 3=iso9660, 4=fat16
.equ FD_DEV_TYPE,       0x08            ; 8B: 0=console, 1=scsi_disk, 2=scsi_cd
.equ FD_SCSI_ID,        0x10            ; 8B: SCSI target ID (0 or 4)
.equ FD_PART_LBA,       0x18            ; 8B: partition start LBA
.equ FD_PART_SECS,      0x20            ; 8B: partition sector count
.equ FD_FILE_SIZE,      0x28            ; 8B: file size in bytes
.equ FD_FILE_POS,       0x30            ; 8B: current seek offset
.equ FD_START_LBA,      0x38            ; 8B: start LBA (ISO) or start cluster (FAT)
.equ FD_ENTRY_SIZE,     64
