; arc_pecoff.S: Clean-Room Alpha AXP (0x0184) PE32 & Raw COFF Loader
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

        .align  3
arc_stage_va:   .quad 0xFFFFFFFF80800000
arc_reloc_va:   .quad 0xFFFFFFFF80200000
arc_kseg0_lo:   .quad 0xFFFFFFFF80060000

; arc_load(path, top_addr, entry_out, low_out) -> ARC_STATUS
arc_load:
        LDA     $30, -80($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        STQ     $12, 32($30)
        STQ     $13, 40($30)
        STQ     $14, 48($30)
        STQ     $15, 56($30)
        STQ     $18, 64($30)            ; entry_out
        STQ     $19, 72($30)            ; low_out

        ; Open file (mode = 0 RO)
        BIS     $31, $31, $17
        LDA     $18, 60($30)            ; temp fd on stack? No, use 64/72? Let's use ARC_VARS_PA+0x200
        BSR     $27, 99f
99:     LDQ     $18, (arc_vars_va - 99b)($27)
        LDA     $18, 0x200($18)
        BSR     $26, arc_open
        BNE     $0, pecoff_err

        ; Read entire file into staging buffer 0xFFFFFFFF80800000 (in 64 KB chunks)
        BSR     $27, 99f
99:     LDQ     $14, (arc_stage_va - 99b)($27)
pecoff_read_loop:
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDL     $16, 0x200($8)          ; fd
        BIS     $14, $31, $17           ; buf
        LDA     $18, 1($31)
        SLL     $18, 16, $18            ; 65536 bytes
        LDA     $19, 0x208($8)
        BSR     $26, arc_read
        BNE     $0, pecoff_err_close
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDL     $1, 0x208($8)           ; bytes read
        ZAPNOT  $1, 0x0F, $1
        BEQ     $1, pecoff_read_done
        ADDQ    $14, $1, $14
        BR      $31, pecoff_read_loop
pecoff_read_done:

        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDL     $16, 0x200($8)
        BSR     $26, arc_close

        ; Inspect staging buffer ($9 = stage_va)
        BSR     $27, 99f
99:     LDQ     $9, (arc_stage_va - 99b)($27)
        LDWU    $10, 0($9)
        LDA     $11, 0x5A4D($31)        ; "MZ"
        CMPEQ   $10, $11, $12
        BEQ     $12, pecoff_check_raw

        LDL     $10, 0x3C($9)           ; e_lfanew
        ZAPNOT  $10, 0x0F, $10
        ADDQ    $9, $10, $10            ; PE header ptr
        LDL     $11, 0($10)
        LDA     $12, 0x4550($31)        ; "PE\0\0"
        CMPEQ   $11, $12, $12
        BEQ     $12, pecoff_bad_exec
        ADDQ    $10, 4, $10             ; COFF header ptr
        BR      $31, pecoff_parse_coff

pecoff_check_raw:
        BIS     $9, $31, $10            ; COFF header at offset 0

pecoff_parse_coff:
        LDWU    $11, 0($10)             ; Machine
        LDA     $12, IMAGE_FILE_MACHINE_ALPHA($31)
        CMPEQ   $11, $12, $12
        BEQ     $12, pecoff_bad_exec

        LDWU    $11, 2($10)             ; $11 = NumberOfSections
        LDWU    $12, 16($10)            ; $12 = SizeOfOptionalHeader
        ADDQ    $10, 20, $13            ; $13 = OptionalHeader ptr
        ADDQ    $13, $12, $14           ; $14 = SectionTable ptr

        LDL     $15, 16($13)            ; AddressOfEntryPoint (RVA or VA for 0x0107)
        LDWU    $1, 0($13)              ; OptionalHeader Magic
        LDA     $2, 0x0107($31)         ; COFF a.out (0x0107, e.g. SETUPLDR)
        CMPEQ   $1, $2, $2
        BNE     $2, pecoff_coff_0107

        ; PE32 (0x010B)
        ZAPNOT  $15, 0x0F, $15
        LDL     $16, 28($13)            ; ImageBase (sign-extended 32-bit!)
        LDL     $17, 56($13)            ; SizeOfImage
        ZAPNOT  $17, 0x0F, $17
        BR      $31, pecoff_have_base

pecoff_coff_0107:
        ; Raw COFF 0x0107: VirtualAddress in sections is absolute KSEG0!
        ; $15 already holds sign-extended EntryPoint (e.g. 0xFFFFFFFF80600000).
        ; Set load_base ($18) = 0, delta ($19) = 0, and map sections directly.
        BIS     $31, $31, $18           ; load_base = 0
        BIS     $31, $31, $19           ; delta = 0
        SUBQ    $15, $18, $15           ; entry = $15
        LDA     $17, 5($31)
        SLL     $17, 16, $17            ; SizeOfImage est = 320 KB for MemDesc
        BR      $31, 4f

pecoff_have_base:

        ; Determine load_base ($18): if ImageBase < 0xFFFFFFFF80060000, relocate to 0xFFFFFFFF80200000
        BSR     $27, 99f
99:     LDQ     $19, (arc_kseg0_lo - 99b)($27)
        CMPULT  $16, $19, $20
        BEQ     $20, 1f
        BSR     $27, 99f
99:     LDQ     $18, (arc_reloc_va - 99b)($27)
        BR      $31, 2f
1:      BIS     $16, $31, $18
2:      SUBQ    $18, $16, $19           ; $19 = delta = load_base - ImageBase

        ; Zero SizeOfImage bytes at load_base ($18)
        BIS     $18, $31, $20
        BIS     $17, $31, $21
3:      BLE     $21, 4f
        STQ     $31, 0($20)
        ADDQ    $20, 8, $20
        SUBQ    $21, 8, $21
        BR      $31, 3b

4:      ; Map sections ($11 = num_sec, $14 = sec_tbl)
        BIS     $11, $31, $20
        BIS     $14, $31, $21
sec_loop:
        BEQ     $20, sec_done
        LDL     $22, 12($21)            ; VirtualAddress (sign-extended)
        BEQ     $18, 5f
        ZAPNOT  $22, 0x0F, $22
5:      LDL     $23, 16($21)            ; SizeOfRawData
        ZAPNOT  $23, 0x0F, $23
        LDL     $24, 20($21)            ; PointerToRawData
        ZAPNOT  $24, 0x0F, $24
        ADDQ    $18, $22, $22           ; dst = load_base + VirtualAddress
        BEQ     $23, sec_next
        BEQ     $24, sec_zero
        ADDQ    $9, $24, $24            ; src = stage_va + PointerToRawData
sec_copy:
        LDBU    $25, 0($24)
        STB     $25, 0($22)
        ADDQ    $24, 1, $24
        ADDQ    $22, 1, $22
        SUBQ    $23, 1, $23
        BNE     $23, sec_copy
        BR      $31, sec_next
sec_zero:
        STB     $31, 0($22)
        ADDQ    $22, 1, $22
        SUBQ    $23, 1, $23
        BNE     $23, sec_zero
sec_next:
        ADDQ    $21, 40, $21
        SUBQ    $20, 1, $20
        BR      $31, sec_loop

sec_done:
        ; Apply .reloc if delta ($19) != 0 and DataDirectory[5] (+136) is present
        BEQ     $19, reloc_done
        LDL     $20, 136($13)           ; BaseReloc RVA
        ZAPNOT  $20, 0x0F, $20
        LDL     $21, 140($13)           ; BaseReloc Size
        ZAPNOT  $21, 0x0F, $21
        BEQ     $20, reloc_done
        BEQ     $21, reloc_done

        ADDQ    $18, $20, $20           ; $20 = reloc ptr
        ADDQ    $20, $21, $21           ; $21 = reloc end
reloc_blk_loop:
        CMPULT  $20, $21, $22
        BEQ     $22, reloc_done
        LDL     $22, 0($20)             ; Page RVA
        ZAPNOT  $22, 0x0F, $22
        LDL     $23, 4($20)             ; SizeOfBlock
        ZAPNOT  $23, 0x0F, $23
        BLE     $23, reloc_done
        ADDQ    $20, $23, $24           ; block end
        ADDQ    $20, 8, $20             ; first entry
reloc_ent_loop:
        CMPULT  $20, $24, $25
        BEQ     $25, reloc_blk_loop
        LDWU    $25, 0($20)
        ADDQ    $20, 2, $20
        SRL     $25, 12, $27            ; type
        LDA     $28, 0xFFF($31)
        AND     $25, $28, $25           ; offset
        ADDQ    $18, $22, $28
        ADDQ    $28, $25, $28           ; target VA
        BEQ     $27, reloc_ent_loop     ; 0 = ABSOLUTE
        CMPEQ   $27, IMAGE_REL_BASED_HIGHLOW, $1
        BNE     $1, reloc_highlow
        CMPEQ   $27, IMAGE_REL_BASED_LOW, $1
        BNE     $1, reloc_low
        CMPEQ   $27, IMAGE_REL_BASED_HIGH, $1
        BNE     $1, reloc_high
        CMPEQ   $27, IMAGE_REL_BASED_HIGHADJ, $1
        BNE     $1, reloc_highadj
        BR      $31, reloc_ent_loop

reloc_highlow:
        LDL     $1, 0($28)
        ADDL    $1, $19, $1
        STL     $1, 0($28)
        BR      $31, reloc_ent_loop
reloc_low:
        LDWU    $1, 0($28)
        ADDQ    $1, $19, $1
        STW     $1, 0($28)
        BR      $31, reloc_ent_loop
reloc_high:
        LDWU    $1, 0($28)
        SRL     $19, 16, $2
        ADDQ    $1, $2, $1
        STW     $1, 0($28)
        BR      $31, reloc_ent_loop
reloc_highadj:
        ; PE/COFF IMAGE_REL_BASED_HIGHADJ: combine current high halfword with
        ; paired signed 16-bit low halfword at 0($20), add delta + 0x8000, store high 16.
        LDWU    $1, 0($28)
        SLL     $1, 16, $1
        LDWU    $2, 0($20)
        SEXTW   $2, $2
        ADDQ    $1, $2, $1
        ADDQ    $1, $19, $1
        LDA     $2, (0x8000 - 0x10000)($31)
        ZAPNOT  $2, 0x03, $2
        ADDQ    $1, $2, $1
        SRL     $1, 16, $1
        STW     $1, 0($28)
        ADDQ    $20, 2, $20             ; skip paired low word
        BR      $31, reloc_ent_loop

reloc_done:
        ; Mark LoadedProgram in MEMORY_DESCRIPTOR table
        BIS     $18, $31, $16
        BNE     $16, 1f
        BIS     $15, $31, $16           ; COFF 0x0107: use entry VA for MemDesc
1:      LDA     $1, 0x3FFF($31)
        SLL     $1, 16, $1
        LDA     $2, (0xFFFF - 0x10000)($31)
        ZAPNOT  $2, 0x03, $2
        BIS     $1, $2, $1              ; 0x3FFFFFFF
        AND     $16, $1, $16
        BIS     $17, $31, $17
        ; Save $15 (entry RVA) and $18 (load_base) across call
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        ADDQ    $18, $15, $1
        STQ     $1, 0x210($8)
        STQ     $18, 0x218($8)
        BSR     $26, arc_mem_mark_loaded

        CALL_PAL NT_IMB

        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDQ     $1, 0x210($8)
        LDQ     $2, 0x218($8)
        LDQ     $18, 64($30)            ; entry_out
        BEQ     $18, 1f
        STL     $1, 0($18)
1:      LDQ     $19, 72($30)            ; low_out
        BEQ     $19, 2f
        STL     $2, 0($19)
2:      LDA     $0, ESUCCESS($31)
        BR      $31, pecoff_ret

pecoff_bad_exec:
        LDA     $0, ENOEXEC($31)
        BR      $31, pecoff_ret
pecoff_err_close:
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDL     $16, 0x200($8)
        BSR     $26, arc_close
pecoff_err:
        LDA     $0, ENOENT($31)
pecoff_ret:
        LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDQ     $11, 24($30)
        LDQ     $12, 32($30)
        LDQ     $13, 40($30)
        LDQ     $14, 48($30)
        LDQ     $15, 56($30)
        LDA     $30, 80($30)
        RET     $31, ($26), 1

; arc_invoke(entry_addr, stack_addr, argc, argv, envp)
arc_invoke:
        ADDL    $16, 0, $8              ; sign-extend 32-bit KSEG0 entry
        BIS     $18, $31, $16           ; a0 = argc
        ADDL    $19, 0, $17             ; a1 = argv (sign-extended if non-zero)
        ADDL    $20, 0, $18             ; a2 = envp
        JMP     $31, ($8), 0

; arc_execute(path, argc, argv, envp)
arc_execute:
        LDA     $30, -32($30)
        STQ     $26, 0($30)
        STQ     $17, 8($30)             ; argc
        STQ     $18, 16($30)            ; argv
        STQ     $19, 24($30)            ; envp
        BIS     $31, $31, $17           ; top_addr = 0
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDA     $18, 0x220($8)          ; entry_out
        LDA     $19, 0x224($8)          ; low_out
        BSR     $26, arc_load
        BNE     $0, 1f
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDL     $16, 0x220($8)
        BIS     $31, $31, $17
        LDQ     $18, 8($30)
        LDQ     $19, 16($30)
        LDQ     $20, 24($30)
        BSR     $26, arc_invoke
1:      LDQ     $26, 0($30)
        LDA     $30, 32($30)
        RET     $31, ($26), 1
