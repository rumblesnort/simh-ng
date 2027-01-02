#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""FB-018 Stage 3 verification suite: AMD Opteron K8 (SET MACHINE K8),
clean-room ACPI 2.0c tables (RSDP/XSDT/FADT/MADT/SRAT/DSDT + _S5 soft power-off),
4-level PML4 Long Mode paging, R8-R15, RIP-relative addressing, SYSCALL/SYSRET,
SWAPGS, MMX + SSE + SSE2 + FXSAVE/FXRSTOR, and clean PM1a_CNT \_S5 power-off."""

import os
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIOS_DIR = os.path.join(ROOT, "x86", "BIOS")
BIN_DIR = os.path.join(ROOT, "BIN")
K8_ROM = os.path.join(BIOS_DIR, "build", "bios_k8_opteron.bin")

K8_KERNEL_ASM = r"""
BITS 16
ORG 0x7C00

start16:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    ; Load 3 sectors (CHS 0,0,2..4) to 0x0000:0x7E00
    mov ah, 0x02
    mov al, 3
    mov ch, 0
    mov cl, 2
    mov dh, 0
    mov dl, 0x00
    mov bx, 0x7E00
    int 0x13

    ; Load GDT & enter 32-bit protected mode
    lgdt [gdt_desc]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp 0x08:pm32

ALIGN 8
gdt_start:
    dq 0x0000000000000000       ; 0x00: null
    dq 0x00CF9A000000FFFF       ; 0x08: 32-bit code
    dq 0x00CF92000000FFFF       ; 0x10: 32-bit data
    dq 0x00AF9A000000FFFF       ; 0x18: 64-bit code (L=1, D=0)
    dq 0x00CF92000000FFFF       ; 0x20: 64-bit data
gdt_end:
gdt_desc:
    dw gdt_end - gdt_start - 1
    dd gdt_start

times 510 - ($ - $$) db 0
dw 0xAA55

; Sector 2+: 32-bit bootstrap -> 64-bit Long Mode -> ACPI 2.0 + SSE2 self-test
BITS 32
pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x9000

    ; Build 4-level identity page tables at 0x10000..0x12FFF (2 MB PS pages, 0..16 MB)
    xor eax, eax
    mov edi, 0x10000
    mov ecx, 0x3000 / 4
    rep stosd

    ; PML4[0] -> PDPT at 0x11000 (P | W | U = 7)
    mov dword [0x10000], 0x11007
    ; PDPT[0] -> PD at 0x12000 (P | W | U = 7)
    mov dword [0x11000], 0x12007
    ; PD[0..511] -> 2 MB pages 0x00000000..0x3FFFFFFF (1 GB identity map, P | W | U | PS = 0x87)
    mov edi, 0x12000
    mov eax, 0x00000087
    mov ecx, 512
.pd_loop:
    mov [edi], eax
    add eax, 0x00200000
    add edi, 8
    loop .pd_loop

    ; Enable PAE (bit 5) + OSFXSR (bit 9)
    mov eax, cr4
    or eax, (1 << 5) | (1 << 9)
    mov cr4, eax

    ; Set CR3 = 0x10000
    mov eax, 0x10000
    mov cr3, eax

    ; Set IA32_EFER: SCE (0) | LME (8) | NXE (11)
    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 << 0) | (1 << 8) | (1 << 11)
    wrmsr

    ; Enable Paging (CR0.PG = bit 31) -> activates EFER.LMA
    mov eax, cr0
    or eax, (1 << 31)
    mov cr0, eax

    ; Far jump into 64-bit Long Mode (CS selector 0x18, L=1)
    jmp 0x18:lm64

BITS 64
lm64:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov rsp, 0x18000

    ; 1. Verify R8-R15 64-bit operations & 32-bit zero-extension rule
    mov r8, 0xDEADBEEFCAFEBABE
    mov r8d, 0x12345678         ; Must zero upper 32 bits!
    mov rax, 0x0000000012345678
    cmp r8, rax
    jne fail_r8

    ; 2. Verify RIP-relative load
    mov rax, [rel rip_magic]
    mov rbx, 0x5A5AA5A511223344
    cmp rax, rbx
    jne fail_rip

    ; 3. Verify FS.base / GS.base / KernelGSBase + SWAPGS
    mov ecx, 0xC0000101         ; GS_BASE
    mov eax, 0x11112222
    xor edx, edx
    wrmsr
    mov ecx, 0xC0000102         ; KERNEL_GS_BASE
    mov eax, 0x33334444
    xor edx, edx
    wrmsr
    swapgs
    mov ecx, 0xC0000101         ; GS_BASE should now be 0x33334444
    rdmsr
    cmp eax, 0x33334444
    jne fail_swapgs
    swapgs

    ; 4. Verify SYSCALL / SYSRET
    mov ecx, 0xC0000081         ; STAR
    xor eax, eax
    mov edx, 0x00180018
    wrmsr
    mov ecx, 0xC0000082         ; LSTAR
    lea rax, [rel syscall_target]
    mov rdx, rax
    shr rdx, 32
    wrmsr
    mov r12, 0
    syscall
after_syscall:
    cmp r12, 0x7777
    jne fail_syscall

    ; 5. Verify MMX (MOVD, PADDW, EMMS)
    mov eax, 0x00020003
    movd mm0, eax
    mov eax, 0x00050004
    movd mm1, eax
    paddw mm0, mm1
    movd eax, mm0
    cmp eax, 0x00070007
    jne fail_mmx
    emms

    ; 6. Verify SSE2 (CVTSI2SD, MULSD, ADDPD, PXOR, FXSAVE/FXRSTOR)
    mov r9, 7
    cvtsi2sd xmm0, r9           ; 7.0
    mulsd xmm0, xmm0            ; 49.0
    cvttsd2si rax, xmm0
    cmp rax, 49
    jne fail_sse2

    pxor xmm2, xmm2
    movdqu [rel sse_buf], xmm0
    mov rdi, 0x14000
    fxsave [rdi]
    pxor xmm0, xmm0
    fxrstor [rdi]
    cvttsd2si rax, xmm0
    cmp rax, 49
    jne fail_fxsave

    ; 7. Verify ACPI 2.0 RSDP at 0xE0000 + checksums on XSDT, FACP, APIC, SRAT, DSDT
    mov rsi, 0xE0000
    cmp dword [rsi], 'RSD '
    jne fail_acpi
    cmp dword [rsi + 4], 'PTR '
    jne fail_acpi
    cmp byte [rsi + 15], 2      ; Revision 2
    jne fail_acpi
    mov ecx, 36
    call acpi_cksum
    test al, al
    jnz fail_acpi

    ; Check XSDT
    mov rsi, [rsi + 24]         ; XsdtAddress (64-bit)
    cmp dword [rsi], 'XSDT'
    jne fail_acpi
    mov ecx, [rsi + 4]          ; Length
    call acpi_cksum
    test al, al
    jnz fail_acpi

    ; Walk 3 XSDT entries: FADT (FACP), MADT (APIC), SRAT
    mov r13, rsi
    mov rsi, [r13 + 36]         ; FACP
    cmp dword [rsi], 'FACP'
    jne fail_acpi
    mov ecx, [rsi + 4]
    call acpi_cksum
    test al, al
    jnz fail_acpi
    mov r14, [rsi + 140]        ; X_DSDT
    mov rsi, [r13 + 44]         ; APIC (MADT)
    cmp dword [rsi], 'APIC'
    jne fail_acpi
    mov ecx, [rsi + 4]
    call acpi_cksum
    test al, al
    jnz fail_acpi
    mov rsi, [r13 + 52]         ; SRAT
    cmp dword [rsi], 'SRAT'
    jne fail_acpi
    mov ecx, [rsi + 4]
    call acpi_cksum
    test al, al
    jnz fail_acpi
    mov rsi, r14                ; DSDT
    cmp dword [rsi], 'DSDT'
    jne fail_acpi
    mov ecx, [rsi + 4]
    call acpi_cksum
    test al, al
    jnz fail_acpi

    ; Success! Print marker to DEBUG_UART (0xBC) and ACPI _S5 soft power-off
    lea rsi, [rel msg_ok]
    call print_str
    mov dx, 0xB004              ; PM1a_CNT
    mov ax, 0x3400              ; SLP_EN (1<<13) | (SLP_TYP=5 << 10)
    out dx, ax
.hang:
    cli
    hlt
    jmp .hang

syscall_target:
    mov r12, 0x7777
    o64 sysret

acpi_cksum:
    push rsi
    push rcx
    xor eax, eax
.lp:
    add al, [rsi]
    inc rsi
    dec ecx
    jnz .lp
    pop rcx
    pop rsi
    ret

print_str:
    lodsb
    test al, al
    jz .done
    out 0xBC, al
    jmp print_str
.done:
    ret

fail_r8:      lea rsi, [rel msg_fr8]; jmp fail_out
fail_rip:     lea rsi, [rel msg_frip]; jmp fail_out
fail_swapgs:  lea rsi, [rel msg_fswg]; jmp fail_out
fail_syscall: lea rsi, [rel msg_fsys]; jmp fail_out
fail_mmx:     lea rsi, [rel msg_fmmx]; jmp fail_out
fail_sse2:    lea rsi, [rel msg_fsse]; jmp fail_out
fail_fxsave:  lea rsi, [rel msg_ffxs]; jmp fail_out
fail_acpi:    lea rsi, [rel msg_facp]; jmp fail_out
fail_out:
    call print_str
    cli
    hlt
    jmp fail_out

ALIGN 8
rip_magic: dq 0x5A5AA5A511223344
sse_buf:   dq 0, 0

msg_ok:   db "K8_STAGE1_LONGMODE_OK", 13, 10, 0
msg_fr8:  db "K8_FAIL_R8", 13, 10, 0
msg_frip: db "K8_FAIL_RIP", 13, 10, 0
msg_fswg: db "K8_FAIL_SWAPGS", 13, 10, 0
msg_fsys: db "K8_FAIL_SYSCALL", 13, 10, 0
msg_fmmx: db "K8_FAIL_MMX", 13, 10, 0
msg_fsse: db "K8_FAIL_SSE2", 13, 10, 0
msg_ffxs: db "K8_FAIL_FXSAVE", 13, 10, 0
msg_facp: db "K8_FAIL_ACPI", 13, 10, 0

times 2048 - ($ - $$) db 0
"""


def _scratch_parent():
    base = os.environ.get("SIMH_IMG_DIR", "")
    if base and os.path.isdir(os.path.join(base, "x86")):
        return os.path.join(base, "x86")
    return None


class TestX86K8Stage3(unittest.TestCase):
    def test_01_k8_longmode_acpi2_sse2_poweroff(self):
        nasm = shutil.which("nasm") or (
            "/opt/homebrew/bin/nasm" if os.path.exists("/opt/homebrew/bin/nasm") else None
        )
        if not nasm:
            self.skipTest("nasm not installed")
        exe = ".exe" if os.name == "nt" else ""
        sim_path = os.path.join(BIN_DIR, f"x86{exe}")
        if not os.path.exists(sim_path):
            self.skipTest(f"missing binary: {sim_path}")

        env = os.environ.copy()
        env["SDL_VIDEODRIVER"] = "dummy"
        env["SDL_AUDIODRIVER"] = "dummy"
        if "/opt/homebrew/bin" not in env.get("PATH", ""):
            env["PATH"] = "/opt/homebrew/bin:" + env.get("PATH", "")

        # Ensure bios_k8_opteron.bin is freshly built
        rb = subprocess.run(
            ["make", "-C", BIOS_DIR, f"NASM={nasm}", "BOARD=k8_opteron"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
        )
        self.assertEqual(rb.returncode, 0, msg=rb.stdout)
        self.assertTrue(os.path.isfile(K8_ROM))

        with tempfile.TemporaryDirectory(prefix="x86_k8_s3_", dir=_scratch_parent()) as td:
            asm_path = os.path.join(td, "k8_test.asm")
            bin_path = os.path.join(td, "k8_test.bin")
            fd_path = os.path.join(td, "k8_fd.img")
            ini_path = os.path.join(td, "k8_test.ini")

            with open(asm_path, "w", encoding="ascii") as f:
                f.write(K8_KERNEL_ASM)
            ra = subprocess.run(
                [nasm, "-f", "bin", "-Werror", asm_path, "-o", bin_path],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=30,
            )
            self.assertEqual(ra.returncode, 0, msg=ra.stdout)
            with open(bin_path, "rb") as f:
                payload = f.read()
            fd = bytearray(1474560)
            fd[:len(payload)] = payload
            with open(fd_path, "wb") as f:
                f.write(fd)

            with open(ini_path, "w", encoding="ascii") as f:
                f.write(
                    "SET CPU MACHINE=K8\n"
                    "DEP NCPUS 1\n"
                    "SET VGA NOWINDOW\n"
                    "SHOW CPU MACHINE\n"
                    f"ATTACH ROM {K8_ROM}\n"
                    f"ATTACH FD {fd_path}\n"
                    "BOOT CPU\n"
                    "QUIT\n"
                )

            popen_kwargs = dict(
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                env=env,
            )
            if os.name != "nt":
                popen_kwargs["start_new_session"] = True
            proc = subprocess.Popen([sim_path, ini_path], **popen_kwargs)
            try:
                raw, _ = proc.communicate(timeout=45)
            except subprocess.TimeoutExpired:
                if os.name != "nt":
                    try:
                        os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                    except OSError:
                        pass
                else:
                    proc.kill()
                proc.communicate(timeout=5)
                raise
            out = raw.decode("utf-8", errors="replace")
            self.assertIn("MACHINE=K8", out)
            self.assertIn("K8 Opteron / AMD-8111", out)
            self.assertIn("K8_STAGE1_LONGMODE_OK", out, msg=out)
            self.assertIn("ACPI S5 soft power-off", out, msg=out)


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
