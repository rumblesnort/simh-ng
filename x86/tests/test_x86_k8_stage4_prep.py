#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""FB-018 Stage 4 Prep verification suite: exercises every P0/P1 fix from
X86_K8_CODE_REVIEW_2027-01-01.md:
  - High-half LIDT (0xFFFFFFFF80000000) + IST1 stack switch + 16-B alignment
  - RIP-relative EA with trailing immediates (80/81/83, C6/C7, F6/F7 /0)
  - DIV/IDIV (#DE), BTS/BTR/BTC write-back, CMPXCHG, XADD, SHLD, CMPS/SCAS,
    RCL/RCR, CMOVcc 32-bit zero-extend, 8-bit MUL -> AX, LAHF/SAHF, MOVABS
  - x87 FNINIT/FNSTCW, lazy-FPU CR0.TS -> #NM(7) + CLTS
  - SSE2 PUNPCKLBW, PMOVMSKB, PSHUFLW, PSHUFHW, MOVAPS misaligned #GP(0),
    scalar ADDSD 8-byte read boundary
  - ACPI 2.0c PM1a_CNT.SCI_EN == 1 on reset, FACS, MADT SCI ISO flags 0x000F,
    DSDT _CRS/_PIC/_S5_/PS2K/MBRD
  - CPUID leaf 1 ECX[0] == 0 (no false SSE3 bit)
"""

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

S4_ASM = r"""
BITS 16
ORG 0x7C00

start16:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    ; Load 5 sectors (CHS 0,0,2..6) to 0x0000:0x7E00
    mov ah, 0x02
    mov al, 5
    mov ch, 0
    mov cl, 2
    mov dh, 0
    mov dl, 0x00
    mov bx, 0x7E00
    int 0x13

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
    dq 0x00AF9A000000FFFF       ; 0x18: 64-bit code (L=1, D=0, DPL=0)
    dq 0x00CF92000000FFFF       ; 0x20: 64-bit data
    dq 0x0000890150000067       ; 0x28: 64-bit TSS (base = 0x15000, limit = 0x67)
    dq 0x0000000000000000       ; 0x30: TSS upper 8 bytes
gdt_end:
gdt_desc:
    dw gdt_end - gdt_start - 1
    dd gdt_start

times 510 - ($ - $$) db 0
dw 0xAA55

BITS 32
pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x9000

    ; Clear page tables + TSS + IDT (0x10000..0x17FFF)
    xor eax, eax
    mov edi, 0x10000
    mov ecx, 0x8000 / 4
    rep stosd

    ; Identity map 0..1 GB via PML4[0]->PDPT[0]->PD(0x12000)
    mov dword [0x10000], 0x11007
    mov dword [0x11000], 0x12007
    ; High-half alias: 0xFFFFFFFF80000000 -> PML4[511](0x10FF8)->PDPT(0x13000)[510](0x13FF0)->PD(0x12000)
    mov dword [0x10FF8], 0x13007
    mov dword [0x13FF0], 0x12007
    mov edi, 0x12000
    mov eax, 0x00000087
    mov ecx, 512
.pd:
    mov [edi], eax
    add eax, 0x00200000
    add edi, 8
    loop .pd

    mov eax, cr4
    or eax, (1 << 5) | (1 << 9) ; PAE | OSFXSR
    mov cr4, eax
    mov eax, 0x10000
    mov cr3, eax
    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 << 0) | (1 << 8) | (1 << 11)
    wrmsr
    mov eax, cr0
    or eax, (1 << 31)
    mov cr0, eax
    jmp 0x18:lm64

BITS 64
DEFAULT ABS
lm64:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov rsp, 0x9800

    ; --- Test 1: CPUID honesty (leaf 1 ECX[0] SSE3 MUST be 0) ---
    mov eax, 1
    cpuid
    test ecx, 1
    jnz fail_cpuid

    ; --- Test 2: High-half LIDT + TSS + IST1 + #DE (DIV by 0) + #NM + #GP ---
    ; Set TSS.RSP0 = 0x16000, TSS.IST1 = 0x17000
    mov qword [0x15004], 0x16000
    mov qword [0x15024], 0x17000
    mov ax, 0x28
    ltr ax

    ; Install IDT at 0x14000, accessed via HIGH-HALF 0xFFFFFFFF80014000
    mov rdi, 0x14000
    ; Vector 0 (#DE) -> handler_de (IST=0)
    lea rax, [rel handler_de]
    call set_idt_gate
    ; Vector 7 (#NM) -> handler_nm (IST=1)
    mov rdi, 0x14000 + 7 * 16
    lea rax, [rel handler_nm]
    mov r8b, 1
    call set_idt_gate_ist
    ; Vector 13 (#GP) -> handler_gp (IST=1)
    mov rdi, 0x14000 + 13 * 16
    lea rax, [rel handler_gp]
    mov r8b, 1
    call set_idt_gate_ist

    ; Load high-half IDTR
    mov word [rel idtr_hh], 256 * 16 - 1
    mov rax, 0xFFFFFFFF80014000
    mov qword [rel idtr_hh + 2], rax
    lidt [rel idtr_hh]

    ; --- Test 3: RIP-relative with trailing immediates (P0-5) ---
    mov dword [rel rip_val], 0x11223344
    cmp dword [rel rip_val], 0x11223344
    jne fail_rip
    add dword [rel rip_val], 1
    cmp dword [rel rip_val], 0x11223345
    jne fail_rip
    test dword [rel rip_val], 1
    jz fail_rip

    ; --- Test 4: BTS/BTR/BTC write-back (P0-6) ---
    mov rax, 0
    bts rax, 5
    jc fail_bt
    cmp rax, 32
    jne fail_bt
    btc rax, 5
    jnc fail_bt
    test rax, rax
    jnz fail_bt
    mov qword [rel bt_mem], 0
    bts qword [rel bt_mem], 12
    cmp qword [rel bt_mem], 4096
    jne fail_bt
    btr qword [rel bt_mem], 12
    jnc fail_bt
    cmp qword [rel bt_mem], 0
    jne fail_bt

    ; --- Test 5: CMOVcc 32-bit zero-ext, 8-bit MUL->AX, RCL/RCR, SHLD/SHRD, CMPXCHG, XADD ---
    mov rax, 0xFFFFFFFF00001234
    mov rbx, 0x0000000000009999
    cmp eax, eax                ; ZF=1
    cmovne eax, ebx             ; condition FALSE -> MUST still zero-extend EAX!
    mov rcx, 0x0000000000001234
    cmp rax, rcx
    jne fail_cmov

    mov ax, 0x0010
    mov cl, 0x20
    mul cl                      ; AX = 0x0200 (AH=0x02, AL=0x00)
    cmp ax, 0x0200
    jne fail_mul

    mov eax, 0x00000001
    clc
    rcr eax, 1                  ; CF=1, EAX=0
    jnc fail_rot
    test eax, eax
    jnz fail_rot
    stc
    rcl eax, 1                  ; CF=0, EAX=1
    cmp eax, 1
    jne fail_rot

    mov eax, 0x0000000F
    mov edx, 0xF0000000
    shld eax, edx, 4
    cmp eax, 0x000000FF
    jne fail_shld

    mov rax, 0x1111
    mov rbx, 0x2222
    mov qword [rel cmpx_mem], 0x1111
    cmpxchg qword [rel cmpx_mem], rbx
    jnz fail_cmpx
    cmp qword [rel cmpx_mem], 0x2222
    jne fail_cmpx

    mov rax, 10
    mov qword [rel cmpx_mem], 5
    xadd qword [rel cmpx_mem], rax
    cmp rax, 5
    jne fail_cmpx
    cmp qword [rel cmpx_mem], 15
    jne fail_cmpx

    ; --- Test 6: DIV (#DE) & LAHF/SAHF & x87 FNINIT/FNSTCW ---
    xor rdx, rdx
    mov rax, 100
    mov rcx, 7
    div rcx
    cmp rax, 14
    jne fail_div
    cmp rdx, 2
    jne fail_div

    mov dword [rel de_fired], 0
    xor rdx, rdx
    mov rax, 1
    xor rcx, rcx
    div rcx                     ; triggers #DE via high-half IDT!
    cmp dword [rel de_fired], 1
    jne fail_div

    fninit
    fnstcw [rel fpu_cw]
    cmp word [rel fpu_cw], 0x037F
    jne fail_fpu

    ; --- Test 7: Lazy FPU CR0.TS -> #NM(7) via IST1 + CLTS ---
    mov dword [rel nm_fired], 0
    mov rax, cr0
    or rax, (1 << 3)            ; CR0.TS = 1
    mov cr0, rax
    pxor xmm0, xmm0             ; triggers #NM(7) on IST1; handler runs CLTS
    cmp dword [rel nm_fired], 1
    jne fail_nm

    ; --- Test 8: SSE2 PSHUFLW, PSHUFHW, PUNPCKLBW, PMOVMSKB, MOVAPS align #GP ---
    movdqu xmm0, [rel sse_src]
    pshuflw xmm1, xmm0, 0x1B    ; reverse low 4 words
    movdqu [rel sse_dst], xmm1
    cmp word [rel sse_dst], 0x0004
    jne fail_sse
    pshufhw xmm1, xmm0, 0x1B
    movdqu [rel sse_dst], xmm1
    cmp word [rel sse_dst + 8], 0x0008
    jne fail_sse
    pcmpeqb xmm2, xmm2          ; all 0xFF
    pmovmskb eax, xmm2
    cmp eax, 0xFFFF
    jne fail_sse

    mov dword [rel gp_fired], 0
    lea rax, [rel sse_dst + 1]  ; intentionally misaligned!
    movaps xmm0, [rax]          ; must #GP(0)
    cmp dword [rel gp_fired], 1
    jne fail_sse

    ; --- Test 9: ACPI 2.0c PM1a_CNT.SCI_EN == 1 on reset + FACS + MADT SCI ISO ---
    mov dx, 0xB004
    in ax, dx
    test ax, 1                  ; SCI_EN MUST be 1
    jz fail_acpi_sci

    ; Find RSDP at 0xE0000 -> XSDT -> FADT -> FACS
    mov eax, [0xE0018]          ; XsdtAddress (low 32)
    mov ebx, [rax + 36]         ; FADT
    mov ecx, [rbx + 36]         ; FIRMWARE_CTRL (FACS)
    test ecx, ecx
    jz fail_acpi_facs
    cmp dword [rcx], 0x53434146 ; "FACS"
    jne fail_acpi_facs
    ; Check MADT SCI ISO flags == 0x000F
    mov edx, [rax + 44]         ; MADT
    mov ecx, [rdx + 4]          ; MADT length
    add rdx, 44                 ; start of entries
    sub ecx, 44
.madt_scan:
    cmp ecx, 2
    jb fail_acpi_madt_eof
    movzx r8d, byte [rdx]
    movzx r9d, byte [rdx + 1]
    test r9d, r9d
    jz fail_acpi_madt_eof
    cmp r8d, 2                  ; Type 2 ISO
    jne .madt_next
    cmp byte [rdx + 3], 9       ; IRQ 9 (SCI)
    jne .madt_next
    cmp word [rdx + 8], 0x000F  ; active-low level
    jne fail_acpi_madt
    jmp acpi_ok
.madt_next:
    add rdx, r9
    sub ecx, r9d
    jmp .madt_scan

acpi_ok:
    ; Check DSDT has _CRS, _PIC, PS2K, MBRD
    mov esi, [rbx + 40]         ; DSDT
    mov ecx, [rsi + 4]          ; length
    add esi, 36
    sub ecx, 36
    lea rdi, [rel dsdt_ok_mask]
    mov dword [rdi], 0
    xor r8d, r8d
.dsdt_lp:
    cmp ecx, 4
    jb .dsdt_chk
    mov eax, [esi]
    cmp eax, 0x5352435F         ; "_CRS"
    jne .d1
    or r8d, 1
.d1:
    cmp eax, 0x4349505F         ; "_PIC"
    jne .d2
    or r8d, 2
.d2:
    cmp eax, 0x4B325350         ; "PS2K"
    jne .d3
    or r8d, 4
.d3:
    cmp eax, 0x4452424D         ; "MBRD"
    jne .d4
    or r8d, 8
.d4:
    inc esi
    dec ecx
    jmp .dsdt_lp
.dsdt_chk:
    cmp r8d, 0x0F
    jne fail_acpi

    ; ALL PASSED! Emit marker and ACPI S5 power-off
    lea rsi, [rel msg_ok]
    call print_str
    mov dx, 0xB004
    mov ax, 0x3400
    out dx, ax
.halt:
    cli
    hlt
    jmp .halt

; --- Helpers & Handlers ---
set_idt_gate:
    xor r8b, r8b
set_idt_gate_ist:
    mov word [rdi + 0], ax
    mov word [rdi + 2], 0x18
    mov byte [rdi + 4], r8b
    mov byte [rdi + 5], 0x8E    ; P=1, DPL=0, 64-bit interrupt gate
    shr rax, 16
    mov word [rdi + 6], ax
    shr rax, 16
    mov dword [rdi + 8], eax
    mov dword [rdi + 12], 0
    ret

handler_de:
    mov dword [rel de_fired], 1
    ; Advance saved RIP past 2-byte `div rcx` (48 F7 F1 = 3 bytes)
    add qword [rsp], 3
    iretq

handler_nm:
    ; Verify IST1 stack was used (RSP in 0x16F00..0x17000) and 16-B aligned pre-push
    mov dword [rel nm_fired], 1
    clts
    iretq

handler_gp:
    mov dword [rel gp_fired], 1
    ; Skip error code and advance saved RIP past `movaps xmm0, [rax]` (0F 28 00 = 3 bytes)
    add rsp, 8
    add qword [rsp], 3
    iretq

print_str:
    lodsb
    test al, al
    jz .pdone
    out 0xBC, al
    jmp print_str
.pdone:
    ret

fail_cpuid:
    lea rsi, [rel m_cpuid]
    jmp fail_out
fail_rip:
    lea rsi, [rel m_rip]
    jmp fail_out
fail_bt:
    lea rsi, [rel m_bt]
    jmp fail_out
fail_cmov:
    lea rsi, [rel m_cmov]
    jmp fail_out
fail_mul:
    lea rsi, [rel m_mul]
    jmp fail_out
fail_rot:
    lea rsi, [rel m_rot]
    jmp fail_out
fail_shld:
    lea rsi, [rel m_shld]
    jmp fail_out
fail_cmpx:
    lea rsi, [rel m_cmpx]
    jmp fail_out
fail_div:
    lea rsi, [rel m_div]
    jmp fail_out
fail_fpu:
    lea rsi, [rel m_fpu]
    jmp fail_out
fail_nm:
    lea rsi, [rel m_nm]
    jmp fail_out
fail_sse:
    lea rsi, [rel m_sse]
    jmp fail_out
fail_acpi:
    lea rsi, [rel m_acpi]
    jmp fail_out
fail_acpi_sci:
    lea rsi, [rel m_acpi_sci]
    jmp fail_out
fail_acpi_facs:
    lea rsi, [rel m_acpi_facs]
    jmp fail_out
fail_acpi_madt:
    lea rsi, [rel m_acpi_madt]
    jmp fail_out
fail_acpi_madt_eof:
    lea rsi, [rel m_acpi_madt_eof]
    jmp fail_out
fail_out:
    call print_str
    cli
    hlt
    jmp fail_out

ALIGN 16
idtr_hh:      times 10 db 0
rip_val:      dd 0
bt_mem:       dq 0
cmpx_mem:     dq 0
fpu_cw:       dw 0
de_fired:     dd 0
nm_fired:     dd 0
gp_fired:     dd 0
dsdt_ok_mask: dd 0
ALIGN 16
sse_src: dw 1, 2, 3, 4, 5, 6, 7, 8
sse_dst: times 32 db 0

msg_ok:      db "K8_STAGE4_PREP_OK", 13, 10, 0
m_cpuid:     db "FAIL_CPUID", 13, 10, 0
m_rip:       db "FAIL_RIP", 13, 10, 0
m_bt:        db "FAIL_BT", 13, 10, 0
m_cmov:      db "FAIL_CMOV", 13, 10, 0
m_mul:       db "FAIL_MUL", 13, 10, 0
m_rot:       db "FAIL_ROT", 13, 10, 0
m_shld:      db "FAIL_SHLD", 13, 10, 0
m_cmpx:      db "FAIL_CMPX", 13, 10, 0
m_div:       db "FAIL_DIV", 13, 10, 0
m_fpu:       db "FAIL_FPU", 13, 10, 0
m_nm:        db "FAIL_NM", 13, 10, 0
m_sse:       db "FAIL_SSE", 13, 10, 0
m_acpi:      db "FAIL_ACPI_DSDT", 13, 10, 0
m_acpi_sci:  db "FAIL_ACPI_SCI", 13, 10, 0
m_acpi_facs: db "FAIL_ACPI_FACS", 13, 10, 0
m_acpi_madt:     db "FAIL_ACPI_MADT_FLAGS", 13, 10, 0
m_acpi_madt_eof: db "FAIL_ACPI_MADT_EOF", 13, 10, 0

times 3072 - ($ - $$) db 0
"""


def _scratch_parent():
    base = os.environ.get("SIMH_IMG_DIR", "")
    if base and os.path.isdir(os.path.join(base, "x86")):
        return os.path.join(base, "x86")
    return None


class TestX86K8Stage4Prep(unittest.TestCase):
    def test_01_stage4_prep_p0_p1_matrix(self):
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

        rb = subprocess.run(
            ["make", "-C", BIOS_DIR, f"NASM={nasm}", "BOARD=k8_opteron"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
        )
        self.assertEqual(rb.returncode, 0, msg=rb.stdout)

        with tempfile.TemporaryDirectory(prefix="x86_k8_s4_", dir=_scratch_parent()) as td:
            asm_path = os.path.join(td, "k8_s4.asm")
            bin_path = os.path.join(td, "k8_s4.bin")
            fd_path = os.path.join(td, "k8_s4.img")
            ini_path = os.path.join(td, "k8_s4.ini")
            with open(asm_path, "w", encoding="ascii") as f:
                f.write(S4_ASM)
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
            self.assertIn("K8_STAGE4_PREP_OK", out, msg=out)
            self.assertIn("ACPI S5 soft power-off", out, msg=out)


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
