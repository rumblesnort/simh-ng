; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; hostfs_sys.asm: Clean-room Windows NT/2000/XP/2003 kernel-mode filesystem
; driver for the SIMH x86 paravirtual HostFS device (I/O 0x5640..0x5647,
; doorbell HOSTFS_CMD_NT = 0x06).
;
; Mounts the host directory attached via `ATTACH HOSTFS <dir>` as drive Z:
; using only base ntoskrnl.exe imports present across NT 4.0, Windows 2000,
; Windows XP (x86), and Windows Server 2003 (x86).
;
; References:
;   - [NT-IO] Windows NT/2000 I/O Manager ABI (DRIVER_OBJECT, DEVICE_OBJECT,
;             IRP, IO_STACK_LOCATION, FILE_OBJECT, File*Information classes)
;   - [PECOFF] PE32 IMAGE_SUBSYSTEM_NATIVE format (linked by mk_sys.py)

bits 32

extern imp_IoCreateDevice
extern imp_IoDeleteDevice
extern imp_IoCreateSymbolicLink
extern imp_IoDeleteSymbolicLink
extern imp_IofCompleteRequest
extern imp_RtlInitUnicodeString
extern imp_KeInitializeEvent
extern imp_KeWaitForSingleObject
extern imp_KeSetEvent
extern imp_MmMapLockedPages

global DriverEntry

; HostFS paravirtual I/O ports
%define HFS_PORT_MAGIC          0x5640
%define HFS_PORT_CMD            0x5646
%define HFS_CMD_NT              0x06
%define HFS_MAGIC_16            0x4846
%define HFS_NT_MAGIC            0x4E544846      ; "FHTN"
%define HFS_NT_VERSION          1

; HostFS NT opcodes
%define OP_PING                 0
%define OP_OPEN                 1
%define OP_CLOSE                2
%define OP_READ                 3
%define OP_WRITE                4
%define OP_QUERY_INFO           5
%define OP_SET_INFO             6
%define OP_READDIR              7
%define OP_QUERY_VOL            8
%define OP_FLUSH                9
%define OP_TRUNCATE             10

; HostFS NT open flags (shifted left 8 in req.flags)
%define HFS_OF_DIR              0x0001
%define HFS_OF_NON_DIR          0x0002
%define HFS_OF_DEL_CLOSE        0x0004
%define HFS_OF_READ             0x0008
%define HFS_OF_WRITE            0x0010
%define HFS_OF_TARGET_DIR       0x0020
%define HFS_RF_RESTART          0x0001

; HostFS SET_INFO sub-ops
%define HFS_SET_EOF             1
%define HFS_SET_DELETE          2
%define HFS_SET_RENAME          3
%define HFS_SET_BASIC           4

; NTSTATUS codes
%define STATUS_SUCCESS                  0x00000000
%define STATUS_NO_MORE_FILES            0x80000006
%define STATUS_NO_SUCH_FILE             0xC000000F
%define STATUS_BUFFER_OVERFLOW          0x80000005
%define STATUS_UNSUCCESSFUL             0xC0000001
%define STATUS_NOT_IMPLEMENTED          0xC0000002
%define STATUS_INVALID_PARAMETER        0xC000000D
%define STATUS_INVALID_DEVICE_REQUEST   0xC0000010
%define STATUS_END_OF_FILE              0xC0000011
%define STATUS_ACCESS_DENIED            0xC0000022
%define STATUS_OBJECT_NAME_INVALID      0xC0000033

; NT device / driver constants
%define FILE_DEVICE_DISK                0x00000007
%define FILE_DEVICE_DISK_FILE_SYSTEM    0x00000008
%define DO_BUFFERED_IO                  0x00000004

; NT CreateOptions
%define FILE_DIRECTORY_FILE             0x00000001
%define FILE_NON_DIRECTORY_FILE         0x00000040
%define FILE_DELETE_ON_CLOSE            0x00001000

; NT IO_STACK_LOCATION flags for QueryDirectory / Create
%define SL_RESTART_SCAN                 0x01
%define SL_RETURN_SINGLE_ENTRY          0x02
%define SL_OPEN_TARGET_DIRECTORY        0x04

; NT struct offsets (32-bit x86)
%define DRV_UNLOAD                      0x34
%define DRV_MAJOR                       0x38
%define DEV_FLAGS                       0x1C
%define IRP_MDL                         0x04
%define IRP_FLAGS                       0x08
%define IRP_SYSBUF                      0x0C
%define IRP_STATUS                      0x18
%define IRP_INFO                        0x1C
%define IRP_USERBUF                     0x3C
%define IRP_STACK                       0x60
%define IRP_PAGING_IO                   0x00000002
%define MDL_FLAGS                       0x06
%define MDL_MAPPED_VA                   0x0C
%define MDL_MAPPED_OR_NONPAGED          0x0005
%define IO_MAJOR                        0x00
%define IO_MINOR                        0x01
%define IO_FLAGS                        0x02
%define IO_PARAMS                       0x04
%define IO_FILEOBJ                      0x18
%define FO_FSCTX                        0x0C
%define FO_FSCTX2                       0x10
%define FO_SOP                          0x14
%define FO_FILENAME_LEN                 0x30
%define FO_FILENAME_BUF                 0x34
%define FO_CURPOS                       0x38

; HFS_NT_REQ offsets (64 bytes)
%define REQ_MAGIC                       0x00
%define REQ_VER                         0x04
%define REQ_OP                          0x06
%define REQ_STATUS                      0x08
%define REQ_INFO                        0x0C
%define REQ_HANDLE                      0x10
%define REQ_FLAGS                       0x14
%define REQ_PATH_LIN                    0x18
%define REQ_PATH_LEN                    0x1C
%define REQ_BUF_LIN                     0x20
%define REQ_BUF_LEN                     0x24
%define REQ_OFFSET                      0x28
%define REQ_AUX64                       0x30
%define REQ_AUX32                       0x38

; HFS_NT_FINFO offsets (40 bytes)
%define FI_CTIME                        0x00
%define FI_ATIME                        0x08
%define FI_WTIME                        0x10
%define FI_EOF                          0x18
%define FI_ATTR                         0x20
%define FI_NAMELEN                      0x24
%define FI_SIZE                         0x28

; Per-slot non-paged FCB (64 bytes): FSRTL_COMMON_FCB_HEADER + SECTION_OBJECT_POINTERS + handle
%define FCB_SIZE                        64
%define FCB_NODE_TYPE                   0x00
%define FCB_NODE_SIZE                   0x02
%define FCB_ALLOC_SIZE                  0x10
%define FCB_FILE_SIZE                   0x18
%define FCB_VALID_LEN                   0x20
%define FCB_SOP                         0x28    ; SECTION_OBJECT_POINTERS (12 bytes)
%define FCB_HANDLE                      0x34    ; 1-based HostFS handle

section .text

; =========================================================================
; Helper: lock/unlock g_mutex (SynchronizationEvent at PASSIVE_LEVEL)
; =========================================================================
hfs_lock:
    push dword 0                ; Timeout = NULL
    push dword 0                ; Alertable = FALSE
    push dword 0                ; WaitMode = KernelMode
    push dword 0                ; WaitReason = Executive
    push dword g_mutex
    call dword [imp_KeWaitForSingleObject]
    ret

hfs_unlock:
    push dword 0                ; Wait = FALSE
    push dword 0                ; Increment = 0
    push dword g_mutex
    call dword [imp_KeSetEvent]
    ret

; =========================================================================
; Helper: zero 64-byte g_req and stamp magic/version/op
; Input: ax = op
; =========================================================================
hfs_req_init:
    push edi
    push ecx
    push eax
    mov edi, g_req
    xor eax, eax
    mov ecx, 16
    rep stosd
    pop eax
    mov dword [g_req + REQ_MAGIC], HFS_NT_MAGIC
    mov word  [g_req + REQ_VER],   HFS_NT_VERSION
    mov word  [g_req + REQ_OP],    ax
    pop ecx
    pop edi
    ret

; =========================================================================
; Helper: ring HostFS NT doorbell (caller holds g_mutex)
; Output: eax = g_req.status
; =========================================================================
hfs_doorbell:
    push edx
    mov dx, HFS_PORT_MAGIC
    mov eax, g_req
    out dx, eax
    mov dx, HFS_PORT_CMD
    mov al, HFS_CMD_NT
    out dx, al
    mov eax, [g_req + REQ_STATUS]
    pop edx
    ret

; =========================================================================
; Helper: extract 1-based HostFS handle from PFILE_OBJECT (ebx) -> eax
; =========================================================================
fo_get_handle:
    mov eax, [ebx + FO_FSCTX]
    test eax, eax
    jz .ret
    mov eax, [eax + FCB_HANDLE]
.ret:
    ret

; =========================================================================
; Helper: resolve kernel VA for an IRP's data buffer (MDL or SystemBuffer)
; Input:  esi = Irp
; Output: eax = kernel VA (0 if unavailable)
; Clobbers: eax, ecx, edx (stdcall if MmMapLockedPages is invoked)
; =========================================================================
get_irp_buf:
    mov eax, [esi + IRP_MDL]
    test eax, eax
    jz .try_sysbuf
    test word [eax + MDL_FLAGS], MDL_MAPPED_OR_NONPAGED
    jz .map_mdl
    mov eax, [eax + MDL_MAPPED_VA]
    ret
.map_mdl:
    push dword 0                ; AccessMode = KernelMode (0)
    push eax                    ; MemoryDescriptorList
    call dword [imp_MmMapLockedPages]
    ret
.try_sysbuf:
    mov eax, [esi + IRP_SYSBUF]
    ret

; =========================================================================
; Helper: complete IRP with status=eax, information=ecx
; Input: esi = Irp, eax = status, ecx = info
; =========================================================================
complete_irp:
    mov [esi + IRP_STATUS], eax
    mov [esi + IRP_INFO], ecx
    push eax
    mov ecx, esi
    xor edx, edx                ; IO_NO_INCREMENT
    call dword [imp_IofCompleteRequest]
    pop eax
    ret

; =========================================================================
; DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
; =========================================================================
DriverEntry:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    ; Check HostFS paravirtual device magic at port 0x5640
    mov dx, HFS_PORT_MAGIC
    in ax, dx
    cmp ax, HFS_MAGIC_16
    jne .no_dev

    ; Initialize SMP synchronization event (signaled = unlocked)
    push dword 1                ; InitialState = TRUE
    push dword 1                ; SynchronizationEvent
    push dword g_mutex
    call dword [imp_KeInitializeEvent]

    ; Ping host to confirm HOSTFS_CMD_NT is active
    call hfs_lock
    mov ax, OP_PING
    call hfs_req_init
    call hfs_doorbell
    mov ebx, eax
    call hfs_unlock
    test ebx, ebx
    js .fail_status

    ; Initialize Unicode device & symlink names
    push dword us_dev_str
    push dword g_dev_name
    call dword [imp_RtlInitUnicodeString]

    push dword us_dos_str
    push dword g_dos_name
    call dword [imp_RtlInitUnicodeString]

    ; IoCreateDevice(DrvObj, 0, &DevName, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &g_dev_obj)
    mov esi, [ebp + 8]          ; DriverObject
    push dword g_dev_obj
    push dword 0                ; Exclusive = FALSE
    push dword 0                ; DeviceCharacteristics = 0
    push dword FILE_DEVICE_DISK_FILE_SYSTEM
    push dword g_dev_name
    push dword 0                ; DeviceExtensionSize = 0
    push esi
    call dword [imp_IoCreateDevice]
    test eax, eax
    js .fail_status

    ; Enable DO_BUFFERED_IO for safe kernel buffers on READ/WRITE/INFO
    mov eax, [g_dev_obj]
    or dword [eax + DEV_FLAGS], DO_BUFFERED_IO

    ; IoCreateSymbolicLink(&DosName, &DevName) -> Z:
    push dword g_dev_name
    push dword g_dos_name
    call dword [imp_IoCreateSymbolicLink]
    test eax, eax
    js .fail_deldev

    ; Fill MajorFunction table with default unsupported handler
    lea edi, [esi + DRV_MAJOR]
    mov eax, disp_unsupported
    mov ecx, 28
    rep stosd

    ; Wire supported IRP_MJ_* handlers
    mov dword [esi + DRV_UNLOAD],              DriverUnload
    mov dword [esi + DRV_MAJOR + 0x00 * 4],    disp_create
    mov dword [esi + DRV_MAJOR + 0x02 * 4],    disp_close
    mov dword [esi + DRV_MAJOR + 0x03 * 4],    disp_read
    mov dword [esi + DRV_MAJOR + 0x04 * 4],    disp_write
    mov dword [esi + DRV_MAJOR + 0x05 * 4],    disp_query_info
    mov dword [esi + DRV_MAJOR + 0x06 * 4],    disp_set_info
    mov dword [esi + DRV_MAJOR + 0x09 * 4],    disp_flush
    mov dword [esi + DRV_MAJOR + 0x0A * 4],    disp_query_vol
    mov dword [esi + DRV_MAJOR + 0x0C * 4],    disp_dir_ctrl
    mov dword [esi + DRV_MAJOR + 0x12 * 4],    disp_cleanup

    xor eax, eax                ; STATUS_SUCCESS
    jmp .ret

.fail_deldev:
    push eax
    push dword [g_dev_obj]
    call dword [imp_IoDeleteDevice]
    mov dword [g_dev_obj], 0
    pop eax
    jmp .ret

.no_dev:
    mov eax, STATUS_UNSUCCESSFUL
.fail_status:
.ret:
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

; =========================================================================
; DriverUnload(PDRIVER_OBJECT DriverObject)
; =========================================================================
DriverUnload:
    push ebp
    mov ebp, esp
    push dword g_dos_name
    call dword [imp_IoDeleteSymbolicLink]
    mov eax, [g_dev_obj]
    test eax, eax
    jz .done
    push eax
    call dword [imp_IoDeleteDevice]
    mov dword [g_dev_obj], 0
.done:
    pop ebp
    ret 4

; =========================================================================
; Default handler for unsupported IRPs
; =========================================================================
disp_unsupported:
    push ebp
    mov ebp, esp
    push esi
    mov esi, [ebp + 12]
    mov eax, STATUS_INVALID_DEVICE_REQUEST
    xor ecx, ecx
    call complete_irp
    pop esi
    pop ebp
    ret 8

disp_cleanup:
    push ebp
    mov ebp, esp
    push esi
    mov esi, [ebp + 12]
    xor eax, eax
    xor ecx, ecx
    call complete_irp
    pop esi
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_CREATE
; =========================================================================
disp_create:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]         ; Irp
    mov edi, [esi + IRP_STACK]  ; IO_STACK_LOCATION
    mov ebx, [edi + IO_FILEOBJ] ; FILE_OBJECT
    test ebx, ebx
    jz .bad_param

    call hfs_lock
    mov ax, OP_OPEN
    call hfs_req_init

    ; Extract Disposition (high byte) & CreateOptions (low 24 bits)
    mov eax, [edi + IO_PARAMS + 0x04]
    mov ecx, eax
    shr ecx, 24                 ; disp
    mov edx, HFS_OF_READ | HFS_OF_WRITE
    test eax, FILE_DIRECTORY_FILE
    jz .not_dir
    or edx, HFS_OF_DIR
.not_dir:
    test eax, FILE_NON_DIRECTORY_FILE
    jz .not_nondir
    or edx, HFS_OF_NON_DIR
.not_nondir:
    test eax, FILE_DELETE_ON_CLOSE
    jz .not_del
    or edx, HFS_OF_DEL_CLOSE
.not_del:
    test byte [edi + IO_FLAGS], SL_OPEN_TARGET_DIRECTORY
    jz .not_tdir
    or edx, HFS_OF_TARGET_DIR
.not_tdir:
    shl edx, 8
    or ecx, edx
    mov [g_req + REQ_FLAGS], ecx

    ; FileName UNICODE_STRING
    movzx eax, word [ebx + FO_FILENAME_LEN]
    mov [g_req + REQ_PATH_LEN], eax
    mov eax, [ebx + FO_FILENAME_BUF]
    mov [g_req + REQ_PATH_LIN], eax

    call hfs_doorbell
    push eax
    mov ecx, [g_req + REQ_INFO]
    mov edx, [g_req + REQ_HANDLE]
    push dword [g_req + REQ_OFFSET + 4] ; file size hi
    push dword [g_req + REQ_OFFSET]     ; file size lo
    push ecx
    push edx
    call hfs_unlock
    pop edx                     ; handle (1..64)
    pop ecx                     ; io_info
    pop eax                     ; size_lo (temporary; real status at [esp+4])
    xchg eax, [esp + 4]         ; eax = NTSTATUS, [esp+4] = size_lo, [esp+0] = size_hi
    test eax, eax
    js .fail_pop_sz

    ; Wire per-slot non-paged FSRTL_COMMON_FCB_HEADER (FileObject->FsContext)
    ; and SECTION_OBJECT_POINTERS (FileObject->SectionObjectPointer) so
    ; MmCreateSection(SEC_IMAGE) / CreateFileMapping work directly from Z:.
    mov dword [ebx + FO_FSCTX], 0
    mov dword [ebx + FO_FSCTX2], 0
    mov dword [ebx + FO_SOP], 0
    mov dword [ebx + FO_CURPOS], 0
    mov dword [ebx + FO_CURPOS + 4], 0

    push eax                    ; save NTSTATUS
    push ecx                    ; save io_info
    lea eax, [edx - 1]
    cmp eax, 64
    jae .skip_fcb
    shl eax, 6                  ; * 64 (FCB_SIZE)
    add eax, g_fcb
    ; Zero 64-byte FCB slot (Resource/PagingIoResource/SOP all NULL)
    push edi
    mov edi, eax
    push eax
    xor eax, eax
    mov ecx, 16
    rep stosd
    pop eax
    pop edi
    mov word [eax + FCB_NODE_TYPE], 0x4846
    mov word [eax + FCB_NODE_SIZE], FCB_SIZE
    mov [eax + FCB_HANDLE], edx
    ; Populate FileSize / ValidDataLength / page-aligned AllocationSize
    mov edx, [esp + 12]         ; size_lo
    mov ecx, [esp + 8]          ; size_hi
    mov [eax + FCB_FILE_SIZE], edx
    mov [eax + FCB_FILE_SIZE + 4], ecx
    mov [eax + FCB_VALID_LEN], edx
    mov [eax + FCB_VALID_LEN + 4], ecx
    add edx, 4095
    adc ecx, 0
    and edx, ~4095
    mov [eax + FCB_ALLOC_SIZE], edx
    mov [eax + FCB_ALLOC_SIZE + 4], ecx
    mov [ebx + FO_FSCTX], eax
    lea edx, [eax + FCB_SOP]
    mov [ebx + FO_SOP], edx
.skip_fcb:
    pop ecx                     ; io_info
    pop eax                     ; NTSTATUS
    add esp, 8                  ; discard size_hi, size_lo
    jmp .done

.fail_pop_sz:
    add esp, 8
    jmp .done

.bad_param:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
.done:
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_CLOSE
; =========================================================================
disp_close:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov ebx, [edi + IO_FILEOBJ]
    test ebx, ebx
    jz .ok
    call fo_get_handle
    test eax, eax
    jz .ok

    call hfs_lock
    call fo_get_handle
    mov edx, eax
    mov ax, OP_CLOSE
    call hfs_req_init
    mov [g_req + REQ_HANDLE], edx
    call hfs_doorbell
    call hfs_unlock
    mov dword [ebx + FO_FSCTX], 0
    mov dword [ebx + FO_SOP], 0

.ok:
    xor eax, eax
    xor ecx, ecx
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_FLUSH_BUFFERS
; =========================================================================
disp_flush:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov ebx, [edi + IO_FILEOBJ]
    call fo_get_handle
    test eax, eax
    jz .ok

    call hfs_lock
    call fo_get_handle
    mov edx, eax
    mov ax, OP_FLUSH
    call hfs_req_init
    mov [g_req + REQ_HANDLE], edx
    call hfs_doorbell
    push eax
    call hfs_unlock
    pop eax
    xor ecx, ecx
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

.ok:
    xor eax, eax
    xor ecx, ecx
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_READ (SystemBuffer for buffered I/O, or MdlAddress for paging I/O)
; =========================================================================
disp_read:
    push ebp
    mov ebp, esp
    sub esp, 16                 ; [ebp-4]=total, [ebp-8]=rem, [ebp-12]=off_lo, [ebp-16]=off_hi
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov ebx, [edi + IO_FILEOBJ]
    mov ecx, [edi + IO_PARAMS + 0x00] ; Length
    test ecx, ecx
    jz .zero_ok

    call get_irp_buf
    test eax, eax
    jz .bad_buf
    push eax                    ; save current buf ptr on stack

    mov ecx, [edi + IO_PARAMS + 0x00] ; reload Length after get_irp_buf
    mov dword [ebp - 4], 0
    mov [ebp - 8], ecx
    mov eax, [edi + IO_PARAMS + 0x08] ; ByteOffset.LowPart
    mov edx, [edi + IO_PARAMS + 0x0C] ; ByteOffset.HighPart
    cmp edx, 0xFFFFFFFF
    jne .have_off
    cmp eax, 0xFFFFFFFE               ; FILE_USE_FILE_POINTER_POSITION
    jne .have_off
    mov eax, [ebx + FO_CURPOS]
    mov edx, [ebx + FO_CURPOS + 4]
.have_off:
    mov [ebp - 12], eax
    mov [ebp - 16], edx

.loop:
    cmp dword [ebp - 8], 0
    je .loop_done
    call hfs_lock
    mov ax, OP_READ
    call hfs_req_init
    mov ecx, [ebp - 8]
    cmp ecx, 65536
    jbe .chunk_ok
    mov ecx, 65536
.chunk_ok:
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov eax, [esp]              ; buf ptr
    mov [g_req + REQ_BUF_LIN], eax
    mov [g_req + REQ_BUF_LEN], ecx
    mov eax, [ebp - 12]
    mov edx, [ebp - 16]
    mov [g_req + REQ_OFFSET], eax
    mov [g_req + REQ_OFFSET + 4], edx
    call hfs_doorbell
    mov ecx, [g_req + REQ_INFO]
    push eax
    push ecx
    call hfs_unlock
    pop ecx
    pop eax

    test eax, eax
    js .loop_err
    test ecx, ecx
    jz .loop_done
    add [ebp - 4], ecx
    sub [ebp - 8], ecx
    add [esp], ecx
    add [ebp - 12], ecx
    adc dword [ebp - 16], 0
    cmp ecx, 65536
    jb .loop_done
    jmp .loop

.loop_err:
    cmp dword [ebp - 4], 0
    je .loop_done_eax
    xor eax, eax                ; partial read succeeded

.loop_done:
    xor eax, eax
.loop_done_eax:
    pop edx                     ; edx = remaining buf ptr (buf + total)
    ; On partial paging-I/O reads (image/data page crossing EOF), zero-fill tail
    test eax, eax
    js .rd_skip_zpad
    test dword [esi + IRP_FLAGS], IRP_PAGING_IO
    jz .rd_skip_zpad
    mov ecx, [ebp - 8]
    test ecx, ecx
    jz .rd_skip_zpad
    push edi
    push eax
    mov edi, edx
    xor eax, eax
    rep stosb
    pop eax
    pop edi
.rd_skip_zpad:
    mov ecx, [ebp - 4]
    ; Update FileObject->CurrentByteOffset only for non-paging I/O
    test dword [esi + IRP_FLAGS], IRP_PAGING_IO
    jnz .rd_skip_curpos
    mov edx, [ebp - 12]
    mov [ebx + FO_CURPOS], edx
    mov edx, [ebp - 16]
    mov [ebx + FO_CURPOS + 4], edx
.rd_skip_curpos:
    call complete_irp
    jmp .out

.zero_ok:
    xor eax, eax
    xor ecx, ecx
    call complete_irp
    jmp .out
.bad_buf:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
    call complete_irp
.out:
    pop edi
    pop esi
    pop ebx
    add esp, 16
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_WRITE (SystemBuffer for buffered I/O, or MdlAddress for paging I/O)
; =========================================================================
disp_write:
    push ebp
    mov ebp, esp
    sub esp, 16
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov ebx, [edi + IO_FILEOBJ]
    mov ecx, [edi + IO_PARAMS + 0x00]
    test ecx, ecx
    jz .zero_ok

    call get_irp_buf
    test eax, eax
    jz .bad_buf
    push eax

    mov ecx, [edi + IO_PARAMS + 0x00] ; reload Length after get_irp_buf
    mov dword [ebp - 4], 0
    mov [ebp - 8], ecx
    mov eax, [edi + IO_PARAMS + 0x08]
    mov edx, [edi + IO_PARAMS + 0x0C]
    cmp edx, 0xFFFFFFFF
    jne .have_off
    cmp eax, 0xFFFFFFFE               ; FILE_USE_FILE_POINTER_POSITION
    jne .have_off
    mov eax, [ebx + FO_CURPOS]
    mov edx, [ebx + FO_CURPOS + 4]
.have_off:
    mov [ebp - 12], eax
    mov [ebp - 16], edx

.loop:
    cmp dword [ebp - 8], 0
    je .loop_done
    call hfs_lock
    mov ax, OP_WRITE
    call hfs_req_init
    mov ecx, [ebp - 8]
    cmp ecx, 65536
    jbe .chunk_ok
    mov ecx, 65536
.chunk_ok:
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov eax, [esp]
    mov [g_req + REQ_BUF_LIN], eax
    mov [g_req + REQ_BUF_LEN], ecx
    mov eax, [ebp - 12]
    mov edx, [ebp - 16]
    mov [g_req + REQ_OFFSET], eax
    mov [g_req + REQ_OFFSET + 4], edx
    call hfs_doorbell
    mov ecx, [g_req + REQ_INFO]
    ; If FILE_WRITE_TO_END_OF_FILE was requested, adopt host-resolved offset
    cmp dword [ebp - 16], 0xFFFFFFFF
    jne .off_fixed
    cmp dword [ebp - 12], 0xFFFFFFFF
    jne .off_fixed
    mov edx, [g_req + REQ_OFFSET]
    mov [ebp - 12], edx
    mov edx, [g_req + REQ_OFFSET + 4]
    mov [ebp - 16], edx
.off_fixed:
    push eax
    push ecx
    call hfs_unlock
    pop ecx
    pop eax

    test eax, eax
    js .loop_err
    test ecx, ecx
    jz .loop_done
    add [ebp - 4], ecx
    sub [ebp - 8], ecx
    add [esp], ecx
    add [ebp - 12], ecx
    adc dword [ebp - 16], 0
    jmp .loop

.loop_err:
    cmp dword [ebp - 4], 0
    je .loop_done_eax
    xor eax, eax

.loop_done:
    xor eax, eax
.loop_done_eax:
    pop edx
    mov ecx, [ebp - 4]
    test dword [esi + IRP_FLAGS], IRP_PAGING_IO
    jnz .wr_skip_curpos
    mov edx, [ebp - 12]
    mov [ebx + FO_CURPOS], edx
    mov edx, [ebp - 16]
    mov [ebx + FO_CURPOS + 4], edx
.wr_skip_curpos:
    call complete_irp
    jmp .out

.zero_ok:
    xor eax, eax
    xor ecx, ecx
    call complete_irp
    jmp .out
.bad_buf:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
    call complete_irp
.out:
    pop edi
    pop esi
    pop ebx
    add esp, 16
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_QUERY_INFORMATION
; Supports Basic(4), Standard(5), Internal(6), Ea(7), Position(14),
; All(18), NetworkOpen(34), AttributeTag(35).
; =========================================================================
disp_query_info:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov ebx, [edi + IO_FILEOBJ]
    mov ecx, [edi + IO_PARAMS + 0x00] ; Length
    mov edx, [esi + IRP_SYSBUF]       ; SystemBuffer
    test edx, edx
    jz .bad_param

    ; Query host finfo into g_finfo
    call hfs_lock
    mov ax, OP_QUERY_INFO
    call hfs_req_init
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov dword [g_req + REQ_BUF_LIN], g_finfo
    mov dword [g_req + REQ_BUF_LEN], FI_SIZE
    call hfs_doorbell
    push eax
    ; Copy g_finfo into local registers? Better: hold lock briefly across fill
    pop eax
    test eax, eax
    js .unlock_fail

    mov ecx, [edi + IO_PARAMS + 0x00] ; Length
    mov edx, [esi + IRP_SYSBUF]       ; out buf
    mov eax, [edi + IO_PARAMS + 0x04] ; FileInformationClass

    cmp eax, 4
    je .cls_basic
    cmp eax, 5
    je .cls_std
    cmp eax, 6
    je .cls_internal
    cmp eax, 7
    je .cls_ea
    cmp eax, 9
    je .cls_name
    cmp eax, 14
    je .cls_pos
    cmp eax, 18
    je .cls_all
    cmp eax, 34
    je .cls_netopen
    cmp eax, 35
    je .cls_attrtag
    call hfs_unlock
    mov eax, STATUS_NOT_IMPLEMENTED
    xor ecx, ecx
    jmp .done

.cls_basic:
    cmp ecx, 40
    jb .unlock_overflow
    call fill_basic_info
    call hfs_unlock
    xor eax, eax
    mov ecx, 40
    jmp .done

.cls_std:
    cmp ecx, 24
    jb .unlock_overflow
    call fill_std_info
    call hfs_unlock
    xor eax, eax
    mov ecx, 24
    jmp .done

.cls_internal:
    cmp ecx, 8
    jb .unlock_overflow
    call fo_get_handle
    mov [edx], eax
    mov dword [edx + 4], 0
    call hfs_unlock
    xor eax, eax
    mov ecx, 8
    jmp .done

.cls_ea:
    cmp ecx, 4
    jb .unlock_overflow
    mov dword [edx], 0
    call hfs_unlock
    xor eax, eax
    mov ecx, 4
    jmp .done

.cls_name:
    ; FILE_NAME_INFORMATION: +0x00 FileNameLength, +0x04 FileName[]
    cmp ecx, 4
    jb .unlock_overflow
    movzx eax, word [ebx + FO_FILENAME_LEN]
    mov [edx], eax
    sub ecx, 4                  ; available bytes for name
    push esi
    push edi
    mov esi, [ebx + FO_FILENAME_BUF]
    lea edi, [edx + 4]
    cmp ecx, eax
    jb .cls_name_trunc
    mov ecx, eax
    test esi, esi
    jz .cls_name_nocopy
    rep movsb
.cls_name_nocopy:
    pop edi
    pop esi
    push eax
    call hfs_unlock
    pop ecx
    add ecx, 4
    xor eax, eax
    jmp .done
.cls_name_trunc:
    push ecx
    test esi, esi
    jz .cls_name_trunc_done
    rep movsb
.cls_name_trunc_done:
    pop ecx
    pop edi
    pop esi
    push ecx
    call hfs_unlock
    pop ecx
    add ecx, 4
    mov eax, STATUS_BUFFER_OVERFLOW
    jmp .done

.cls_pos:
    cmp ecx, 8
    jb .unlock_overflow
    mov eax, [ebx + FO_CURPOS]
    mov [edx], eax
    mov eax, [ebx + FO_CURPOS + 4]
    mov [edx + 4], eax
    call hfs_unlock
    xor eax, eax
    mov ecx, 8
    jmp .done

.cls_all:
    cmp ecx, 100
    jb .unlock_overflow
    push edi
    push esi
    mov edi, edx
    xor eax, eax
    mov ecx, 25
    rep stosd
    pop esi
    pop edi
    call fill_basic_info        ; +0..39 (40B)
    add edx, 40
    call fill_std_info          ; +40..63 (24B)
    call fo_get_handle
    mov [edx + 24], eax         ; Internal +64..71 (8B)
    mov eax, [ebx + FO_CURPOS]
    mov [edx + 40], eax         ; Position +80..87 (8B)
    mov eax, [ebx + FO_CURPOS + 4]
    mov [edx + 44], eax
    call hfs_unlock
    xor eax, eax
    mov ecx, 100
    jmp .done

.cls_netopen:
    cmp ecx, 56
    jb .unlock_overflow
    mov eax, [g_finfo + FI_CTIME]
    mov [edx + 0x00], eax
    mov eax, [g_finfo + FI_CTIME + 4]
    mov [edx + 0x04], eax
    mov eax, [g_finfo + FI_ATIME]
    mov [edx + 0x08], eax
    mov eax, [g_finfo + FI_ATIME + 4]
    mov [edx + 0x0C], eax
    mov eax, [g_finfo + FI_WTIME]
    mov [edx + 0x10], eax
    mov eax, [g_finfo + FI_WTIME + 4]
    mov [edx + 0x14], eax
    mov eax, [g_finfo + FI_WTIME]
    mov [edx + 0x18], eax
    mov eax, [g_finfo + FI_WTIME + 4]
    mov [edx + 0x1C], eax
    mov eax, [g_finfo + FI_EOF]
    mov [edx + 0x20], eax
    mov [edx + 0x28], eax
    mov eax, [g_finfo + FI_EOF + 4]
    mov [edx + 0x24], eax
    mov [edx + 0x2C], eax
    mov eax, [g_finfo + FI_ATTR]
    mov [edx + 0x30], eax
    mov dword [edx + 0x34], 0
    call hfs_unlock
    xor eax, eax
    mov ecx, 56
    jmp .done

.cls_attrtag:
    cmp ecx, 8
    jb .unlock_overflow
    mov eax, [g_finfo + FI_ATTR]
    mov [edx], eax
    mov dword [edx + 4], 0
    call hfs_unlock
    xor eax, eax
    mov ecx, 8
    jmp .done

.unlock_overflow:
    call hfs_unlock
    mov eax, STATUS_BUFFER_OVERFLOW
    xor ecx, ecx
    jmp .done
.unlock_fail:
    push eax
    call hfs_unlock
    pop eax
    xor ecx, ecx
    jmp .done
.bad_param:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
.done:
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

; Fill FILE_BASIC_INFORMATION (40 bytes) at [edx] from g_finfo
fill_basic_info:
    mov eax, [g_finfo + FI_CTIME]
    mov [edx + 0x00], eax
    mov eax, [g_finfo + FI_CTIME + 4]
    mov [edx + 0x04], eax
    mov eax, [g_finfo + FI_ATIME]
    mov [edx + 0x08], eax
    mov eax, [g_finfo + FI_ATIME + 4]
    mov [edx + 0x0C], eax
    mov eax, [g_finfo + FI_WTIME]
    mov [edx + 0x10], eax
    mov eax, [g_finfo + FI_WTIME + 4]
    mov [edx + 0x14], eax
    mov eax, [g_finfo + FI_WTIME]
    mov [edx + 0x18], eax
    mov eax, [g_finfo + FI_WTIME + 4]
    mov [edx + 0x1C], eax
    mov eax, [g_finfo + FI_ATTR]
    mov [edx + 0x20], eax
    mov dword [edx + 0x24], 0
    ret

; Fill FILE_STANDARD_INFORMATION (24 bytes) at [edx] from g_finfo
fill_std_info:
    mov eax, [g_finfo + FI_EOF]
    mov ecx, [g_finfo + FI_EOF + 4]
    mov [edx + 0x08], eax       ; EndOfFile.LowPart
    mov [edx + 0x0C], ecx       ; EndOfFile.HighPart
    ; AllocationSize = EndOfFile rounded up to 4096-byte page boundary
    add eax, 4095
    adc ecx, 0
    and eax, ~4095
    mov [edx + 0x00], eax       ; AllocationSize.LowPart
    mov [edx + 0x04], ecx       ; AllocationSize.HighPart
    mov dword [edx + 0x10], 1   ; NumberOfLinks = 1
    mov byte  [edx + 0x14], 0   ; DeletePending = 0
    mov eax, [g_finfo + FI_ATTR]
    test eax, 0x10              ; FILE_ATTRIBUTE_DIRECTORY
    setnz al
    mov byte [edx + 0x15], al   ; Directory
    mov word [edx + 0x16], 0
    ret

; =========================================================================
; IRP_MJ_SET_INFORMATION
; Supports Basic(4), Rename(10), Disposition(13), Position(14),
; Allocation(19), EndOfFile(20).
; =========================================================================
disp_set_info:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov ebx, [edi + IO_FILEOBJ]
    mov edx, [esi + IRP_SYSBUF]
    test edx, edx
    jz .bad_param

    mov eax, [edi + IO_PARAMS + 0x04] ; FileInformationClass
    cmp eax, 4
    je .set_basic
    cmp eax, 10
    je .set_rename
    cmp eax, 13
    je .set_disp
    cmp eax, 14
    je .set_pos
    cmp eax, 19
    je .set_eof
    cmp eax, 20
    je .set_eof
    mov eax, STATUS_NOT_IMPLEMENTED
    xor ecx, ecx
    jmp .done

.set_pos:
    mov eax, [edx]
    mov [ebx + FO_CURPOS], eax
    mov eax, [edx + 4]
    mov [ebx + FO_CURPOS + 4], eax
    xor eax, eax
    xor ecx, ecx
    jmp .done

.set_disp:
    call hfs_lock
    mov ax, OP_SET_INFO
    call hfs_req_init
    mov edx, [esi + IRP_SYSBUF]
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov dword [g_req + REQ_AUX32], HFS_SET_DELETE
    movzx eax, byte [edx]
    mov [g_req + REQ_AUX64], eax
    call hfs_doorbell
    call hfs_unlock
    xor ecx, ecx
    jmp .done

.set_eof:
    call hfs_lock
    mov ax, OP_SET_INFO
    call hfs_req_init
    mov edx, [esi + IRP_SYSBUF]
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov dword [g_req + REQ_AUX32], HFS_SET_EOF
    mov eax, [edx]
    mov [g_req + REQ_OFFSET], eax
    mov eax, [edx + 4]
    mov [g_req + REQ_OFFSET + 4], eax
    call hfs_doorbell
    call hfs_unlock
    xor ecx, ecx
    jmp .done

.set_basic:
    call hfs_lock
    mov ax, OP_SET_INFO
    call hfs_req_init
    mov edx, [esi + IRP_SYSBUF]
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov dword [g_req + REQ_AUX32], HFS_SET_BASIC
    mov eax, [edx + 0x10]       ; LastWriteTime
    mov [g_req + REQ_OFFSET], eax
    mov eax, [edx + 0x14]
    mov [g_req + REQ_OFFSET + 4], eax
    call hfs_doorbell
    call hfs_unlock
    xor ecx, ecx
    jmp .done

.set_rename:
    ; FILE_RENAME_INFORMATION: +0x00 Replace, +0x04 RootDir, +0x08 NameLen, +0x0C Name[]
    ; IO_STACK_LOCATION Parameters.SetFile.FileObject (+0x08) holds TargetFileObject
    mov ecx, [edx + 0x08]
    lea eax, [edx + 0x0C]
    push eax
    push ecx
    call hfs_lock
    mov ax, OP_SET_INFO
    call hfs_req_init
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov dword [g_req + REQ_AUX32], HFS_SET_RENAME
    ; Pass target parent directory handle in REQ_AUX64 if TargetFileObject provided
    mov edx, [edi + IO_PARAMS + 0x08]
    test edx, edx
    jz .ren_no_tdir
    mov edx, [edx + FO_FSCTX]
    test edx, edx
    jz .ren_no_tdir
    mov edx, [edx + FCB_HANDLE]
    mov [g_req + REQ_AUX64], edx
.ren_no_tdir:
    ; Pass ReplaceIfExists flag in REQ_FLAGS bit 0
    mov edx, [esi + IRP_SYSBUF]
    movzx edx, byte [edx]
    mov [g_req + REQ_FLAGS], edx
    pop ecx
    pop eax
    mov [g_req + REQ_BUF_LIN], eax
    mov [g_req + REQ_BUF_LEN], ecx
    call hfs_doorbell
    call hfs_unlock
    xor ecx, ecx
    jmp .done

.bad_param:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
.done:
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

; =========================================================================
; IRP_MJ_QUERY_VOLUME_INFORMATION
; Supports Volume(1), Size(3), Device(4), Attribute(5), FullSize(7).
; =========================================================================
disp_query_vol:
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    mov edx, [esi + IRP_SYSBUF]
    mov ecx, [edi + IO_PARAMS + 0x00]
    test edx, edx
    jz .bad_param

    mov eax, [edi + IO_PARAMS + 0x04] ; FsInformationClass
    cmp eax, 1
    je .vol_info
    cmp eax, 3
    je .vol_size
    cmp eax, 4
    je .vol_dev
    cmp eax, 5
    je .vol_attr
    cmp eax, 7
    je .vol_fullsize
    mov eax, STATUS_NOT_IMPLEMENTED
    xor ecx, ecx
    jmp .done

.vol_info:
    ; FILE_FS_VOLUME_INFORMATION: 18 + 12 ("HostFS") = 30 bytes
    cmp ecx, 30
    jb .overflow
    mov dword [edx + 0x00], 0
    mov dword [edx + 0x04], 0
    mov dword [edx + 0x08], 0x48465331 ; serial "HFS1"
    mov dword [edx + 0x0C], 12         ; VolumeLabelLength
    mov byte  [edx + 0x10], 0          ; SupportsObjects
    mov byte  [edx + 0x11], 0
    push esi
    push edi
    mov esi, vol_label
    lea edi, [edx + 0x12]
    mov ecx, 6
    rep movsw
    pop edi
    pop esi
    xor eax, eax
    mov ecx, 30
    jmp .done

.vol_dev:
    cmp ecx, 8
    jb .overflow
    mov dword [edx + 0x00], FILE_DEVICE_DISK
    mov dword [edx + 0x04], 0
    xor eax, eax
    mov ecx, 8
    jmp .done

.vol_attr:
    ; FILE_FS_ATTRIBUTE_INFORMATION: 12 + 12 ("HOSTFS") = 24 bytes
    cmp ecx, 24
    jb .overflow
    mov dword [edx + 0x00], 0x00000006 ; CASE_PRESERVED_NAMES | UNICODE_ON_DISK
    mov dword [edx + 0x04], 255        ; MaximumComponentNameLength
    mov dword [edx + 0x08], 12         ; FileSystemNameLength
    push esi
    push edi
    mov esi, fs_name
    lea edi, [edx + 0x0C]
    mov ecx, 6
    rep movsw
    pop edi
    pop esi
    xor eax, eax
    mov ecx, 24
    jmp .done

.vol_size:
    cmp ecx, 24
    jb .overflow
    push edx
    call hfs_query_vol_host
    pop edx
    test eax, eax
    js .done
    ; Convert bytes -> 4096-byte allocation units (shift right 12)
    mov eax, [g_finfo + 0x00]
    mov ebx, [g_finfo + 0x04]
    shrd eax, ebx, 12
    shr ebx, 12
    mov [edx + 0x00], eax
    mov [edx + 0x04], ebx
    mov eax, [g_finfo + 0x08]
    mov ebx, [g_finfo + 0x0C]
    shrd eax, ebx, 12
    shr ebx, 12
    mov [edx + 0x08], eax
    mov [edx + 0x0C], ebx
    mov dword [edx + 0x10], 8          ; SectorsPerAllocationUnit
    mov dword [edx + 0x14], 512        ; BytesPerSector
    xor eax, eax
    mov ecx, 24
    jmp .done

.vol_fullsize:
    cmp ecx, 32
    jb .overflow
    push edx
    call hfs_query_vol_host
    pop edx
    test eax, eax
    js .done
    mov eax, [g_finfo + 0x00]
    mov ebx, [g_finfo + 0x04]
    shrd eax, ebx, 12
    shr ebx, 12
    mov [edx + 0x00], eax
    mov [edx + 0x04], ebx
    mov eax, [g_finfo + 0x08]
    mov ebx, [g_finfo + 0x0C]
    shrd eax, ebx, 12
    shr ebx, 12
    mov [edx + 0x08], eax
    mov [edx + 0x0C], ebx
    mov [edx + 0x10], eax
    mov [edx + 0x14], ebx
    mov dword [edx + 0x18], 8
    mov dword [edx + 0x1C], 512
    xor eax, eax
    mov ecx, 32
    jmp .done

.overflow:
    mov eax, STATUS_BUFFER_OVERFLOW
    xor ecx, ecx
    jmp .done
.bad_param:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
.done:
    call complete_irp
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret 8

hfs_query_vol_host:
    call hfs_lock
    mov ax, OP_QUERY_VOL
    call hfs_req_init
    mov dword [g_req + REQ_BUF_LIN], g_finfo
    mov dword [g_req + REQ_BUF_LEN], 24
    call hfs_doorbell
    push eax
    call hfs_unlock
    pop eax
    ret

; =========================================================================
; IRP_MJ_DIRECTORY_CONTROL (IRP_MN_QUERY_DIRECTORY = 0x01)
; Supports FileDirectoryInformation(1), FileFullDirectoryInformation(2),
; FileBothDirectoryInformation(3), FileNamesInformation(12).
; =========================================================================
disp_dir_ctrl:
    push ebp
    mov ebp, esp
    sub esp, 20
    ; [ebp-4]=out_buf, [ebp-8]=out_len, [ebp-12]=written, [ebp-16]=prev_entry, [ebp-20]=class
    push ebx
    push esi
    push edi

    mov esi, [ebp + 12]
    mov edi, [esi + IRP_STACK]
    cmp byte [edi + IO_MINOR], 1
    jne .unsupported

    mov ebx, [edi + IO_FILEOBJ]
    mov eax, [edi + IO_PARAMS + 0x08] ; FileInformationClass
    cmp eax, 1
    je .cls_ok
    cmp eax, 2
    je .cls_ok
    cmp eax, 3
    je .cls_ok
    cmp eax, 12
    je .cls_ok
    mov eax, STATUS_NOT_IMPLEMENTED
    xor ecx, ecx
    jmp .done

.cls_ok:
    mov [ebp - 20], eax
    mov eax, [esi + IRP_SYSBUF]
    test eax, eax
    jnz .have_buf
    mov eax, [esi + IRP_USERBUF]
    test eax, eax
    jz .bad_param
.have_buf:
    mov [ebp - 4], eax
    mov eax, [edi + IO_PARAMS + 0x00]
    mov [ebp - 8], eax
    mov dword [ebp - 12], 0
    mov dword [ebp - 16], 0

    call hfs_lock

    ; Check SL_RESTART_SCAN or first scan
    movzx edx, byte [edi + IO_FLAGS]
    mov ecx, [ebx + FO_FSCTX2]  ; cursor
    test dl, SL_RESTART_SCAN
    jz .no_restart
    xor ecx, ecx
.no_restart:
    push edx                    ; save SL_* flags

.next_ent:
    ; Setup READDIR request
    mov ax, OP_READDIR
    call hfs_req_init
    call fo_get_handle
    mov [g_req + REQ_HANDLE], eax
    mov dword [g_req + REQ_BUF_LIN], g_finfo
    mov dword [g_req + REQ_BUF_LEN], FI_SIZE + 520
    mov [g_req + REQ_AUX32], ecx
    ; Only set RESTART flag on the very first entry of a scan
    mov edx, [esp]
    cmp dword [ebp - 12], 0
    jne .not_first
    test dl, SL_RESTART_SCAN
    jz .not_first
    mov dword [g_req + REQ_FLAGS], (HFS_RF_RESTART << 16)
.not_first:
    ; Pattern UNICODE_STRING (only if provided and first entry)
    mov eax, [edi + IO_PARAMS + 0x04]
    test eax, eax
    jz .no_pat
    movzx edx, word [eax]
    mov [g_req + REQ_PATH_LEN], edx
    mov eax, [eax + 4]
    mov [g_req + REQ_PATH_LIN], eax
.no_pat:
    call hfs_doorbell
    mov ecx, [g_req + REQ_AUX32] ; updated cursor
    test eax, eax
    js .end_scan

    ; Compute header size for class
    mov eax, [ebp - 20]
    mov edx, 64                 ; FileDirectoryInformation
    cmp eax, 1
    je .got_hdr
    mov edx, 68                 ; FileFullDirectoryInformation
    cmp eax, 2
    je .got_hdr
    mov edx, 94                 ; FileBothDirectoryInformation
    cmp eax, 3
    je .got_hdr
    mov edx, 12                 ; FileNamesInformation
.got_hdr:
    ; Needed = hdr + name_bytes, aligned up to 8 bytes for NextEntryOffset
    mov eax, [g_finfo + FI_NAMELEN]
    add eax, edx                ; raw entry size
    mov edx, eax
    add edx, 7
    and edx, ~7                 ; aligned size

    ; Check if aligned entry fits in remaining buffer (prevents rep stosd overrun)
    mov eax, [ebp - 12]
    add eax, edx
    cmp eax, [ebp - 8]
    ja .buf_full

    ; Save updated cursor!
    mov [ebx + FO_FSCTX2], ecx

    ; Patch previous entry's NextEntryOffset
    push ecx
    push edx
    mov eax, [ebp - 16]
    test eax, eax
    jz .no_prev
    mov edx, [ebp - 4]
    add edx, [ebp - 12]
    sub edx, eax
    mov [eax], edx
.no_prev:
    ; Write current entry at out_buf + written
    mov edx, [ebp - 4]
    add edx, [ebp - 12]
    mov [ebp - 16], edx

    ; Zero header area
    push edi
    mov edi, edx
    mov ecx, [esp + 4]          ; aligned size (bytes)
    shr ecx, 2
    xor eax, eax
    rep stosd
    pop edi

    ; Populate fields based on class
    mov eax, [ebp - 20]
    cmp eax, 12
    je .fill_names
    ; Common header for classes 1, 2, 3
    mov eax, [g_finfo + FI_CTIME]
    mov [edx + 0x08], eax
    mov eax, [g_finfo + FI_CTIME + 4]
    mov [edx + 0x0C], eax
    mov eax, [g_finfo + FI_ATIME]
    mov [edx + 0x10], eax
    mov eax, [g_finfo + FI_ATIME + 4]
    mov [edx + 0x14], eax
    mov eax, [g_finfo + FI_WTIME]
    mov [edx + 0x18], eax
    mov eax, [g_finfo + FI_WTIME + 4]
    mov [edx + 0x1C], eax
    mov eax, [g_finfo + FI_WTIME]
    mov [edx + 0x20], eax
    mov eax, [g_finfo + FI_WTIME + 4]
    mov [edx + 0x24], eax
    mov eax, [g_finfo + FI_EOF]
    mov [edx + 0x28], eax
    mov [edx + 0x30], eax
    mov eax, [g_finfo + FI_EOF + 4]
    mov [edx + 0x2C], eax
    mov [edx + 0x34], eax
    mov eax, [g_finfo + FI_ATTR]
    mov [edx + 0x38], eax
    mov eax, [g_finfo + FI_NAMELEN]
    mov [edx + 0x3C], eax

    ; Determine FileName destination offset
    mov eax, [ebp - 20]
    mov ecx, 64
    cmp eax, 1
    je .copy_name
    mov ecx, 68
    cmp eax, 2
    je .copy_name
    mov ecx, 94
    jmp .copy_name

.fill_names:
    mov eax, [g_finfo + FI_NAMELEN]
    mov [edx + 0x08], eax
    mov ecx, 12

.copy_name:
    push esi
    push edi
    mov esi, g_finfo + FI_SIZE
    lea edi, [edx + ecx]
    mov ecx, [g_finfo + FI_NAMELEN]
    rep movsb
    pop edi
    pop esi

    pop edx                     ; aligned size
    add [ebp - 12], edx
    pop ecx                     ; cursor

    ; Check SL_RETURN_SINGLE_ENTRY
    mov eax, [esp]
    test al, SL_RETURN_SINGLE_ENTRY
    jnz .ok_done
    jmp .next_ent

.buf_full:
    cmp dword [ebp - 12], 0
    jne .ok_done
    pop edx
    call hfs_unlock
    mov eax, STATUS_BUFFER_OVERFLOW
    xor ecx, ecx
    jmp .done

.end_scan:
    cmp dword [ebp - 12], 0
    jne .ok_done
    pop edx
    call hfs_unlock
    ; First query with no matches -> STATUS_NO_MORE_FILES (or NO_SUCH_FILE)
    mov eax, STATUS_NO_MORE_FILES
    xor ecx, ecx
    jmp .done

.ok_done:
    pop edx
    call hfs_unlock
    xor eax, eax
    mov ecx, [ebp - 12]
    jmp .done

.unsupported:
    mov eax, STATUS_INVALID_DEVICE_REQUEST
    xor ecx, ecx
    jmp .done
.bad_param:
    mov eax, STATUS_INVALID_PARAMETER
    xor ecx, ecx
.done:
    call complete_irp
    pop edi
    pop esi
    pop ebx
    add esp, 20
    pop ebp
    ret 8

; =========================================================================
; Data & BSS
; =========================================================================
align 2
us_dev_str: dw '\','D','e','v','i','c','e','\','H','o','s','t','F','S',0
us_dos_str: dw '\','D','o','s','D','e','v','i','c','e','s','\','Z',':',0
vol_label:  dw 'H','o','s','t','F','S'
fs_name:    dw 'H','O','S','T','F','S'

align 4
g_dev_name: dd 0, 0
g_dos_name: dd 0, 0
g_dev_obj:  dd 0
g_mutex:    times 16 db 0
g_req:      times 64 db 0
g_finfo:    times 600 db 0
align 16
g_fcb:      times (64 * FCB_SIZE) db 0
