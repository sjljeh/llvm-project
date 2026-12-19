// REQUIRES: ia64
// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: lld-link /machine:ia64 /subsystem:console /entry:main /nodefaultlib /out:%t.exe %t.obj
// RUN: llvm-readobj --file-headers --coff-basereloc --unwind %t.exe | FileCheck %s --check-prefix=PE
// RUN: llvm-objdump -d %t.exe | FileCheck %s --check-prefix=DISASM

    .section .sdata, "aws", "progbits"
    .align 8
svar:
    data8 0x123456789ABCDEF0

    .section .data, "aw", "progbits"
    .align 8
dvar:
    data8 0x1111222233334444
    data8 0x5555666677778888

    .section .text, "ax", "progbits"
    .align 16
    .global .callee
    .global callee
    .proc .callee
.callee:
    .prologue
    .body
    mov r8 = 42 ;;
    br.ret.sptk.many b0 ;;
    .endp .callee

    .global .main
    .global main
    .proc .main
.main:
    .prologue
    .save ar.pfs, r35
    alloc r35 = ar.pfs, 0, 4, 0, 0
    .save rp, r34
    mov r34 = b0 ;;
    .body
    addl r14 = @gprel(svar), gp
    addl r15 = @ltoff(dvar + 8), gp
    movl r16 = dvar ;;
    chk.s.m r14, .Lrecovery ;;
    br.call.sptk.many b0 = .callee ;;
    mov b0 = r34
    mov ar.pfs = r35 ;;
    br.ret.sptk.many b0 ;;
    .endp .main

    .section .text$zy, "xr"
    .align 16
    nop.m 0
    nop.i 0
    nop.b 0 ;;
.Lrecovery:
    nop.m 0
    nop.i 0
    br.ret.sptk.many b0 ;;

// PE: Format: COFF-IA64
// PE: Machine: IMAGE_FILE_MACHINE_IA64 (0x200)
// PE: Magic: 0x20B
// PE: SectionAlignment: 8192
// PE: GlobalPtrRVA: 0x
// PE: GlobalPtrSize: 0x0
// PE: Version: 3
// PE: P3: pfs_gr(gr=r35)
// PE: P3: rp_gr(gr=r34)
// PE: Type: IA64_IMM64
// PE: Type: DIR64

// DISASM: mov r8 = 0x2a
// DISASM: br.ret.sptk.many b0 ;;
// DISASM: alloc r35 = ar.pfs, 0x0, 0x4, 0x0, 0x0
// DISASM: br.call.sptk.many b0 =
