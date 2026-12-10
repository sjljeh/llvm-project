// REQUIRES: ia64-registered-target
// RUN: llvm-ias -N so -F COFF32_PLUS -S nops -Q y -o %t.obj %s 2>&1 | FileCheck --check-prefix=STATS %s
// RUN: llvm-readobj --sections --symbols --unwind %t.obj | FileCheck --check-prefix=COFF %s
// RUN: llvm-ias -X explicit -A itanium2 /N so /F COFF32_PLUS /Q y /o %t.slash.obj %s
// RUN: llvm-readobj --sections --symbols --unwind %t.slash.obj | FileCheck --check-prefix=COFF %s
// RUN: llvm-ias -N so -F ELF64 -M rfp -M const_gp -S nops -o %t.o %s
// RUN: llvm-readobj -h --symbols %t.o | FileCheck --check-prefix=ELF %s
// RUN: not llvm-ias -N so -X unwind -W x -o %t.err.obj %s 2>&1 | FileCheck --check-prefix=UNWINDWARN %s

// STATS: llvm-ias added {{[0-9]+}} nops to {{[0-9]+}} genuine syllables
// STATS: this constitutes {{[0-9.]+}}% of total number of syllables

// COFF: Name: .comment
// COFF: Name: .pdata
// COFF: Name: .xdata
// COFF: Name: .rdata
// COFF-DAG: Name: MyFunc
// COFF-DAG: Name: .MyFunc

// ELF: Machine: EM_IA_64 (0x32)
// ELF: EF_IA_64_ABI64 (0x10)
// ELF: EF_IA_64_CONS_GP (0x40)
// ELF: EF_IA_64_REDUCEDFP (0x20)
// ELF: Name: MyFunc

// UNWINDWARN: error: Directive .prologue is ignored in the unwind generation mode

    .section .text, "ax", "progbits"
    .align 32
    .proc MyFunc#
    .global MyFunc#
MyFunc:
    .prologue
    .save ar.pfs, r34
    alloc r34 = ar.pfs, 2, 2, 0, 0
    .save rp, r33
    mov r33 = b0 ;;
    .body
    add r8 = r32, r33 ;;
    mov ar.pfs = r34
    mov b0 = r33 ;;
    br.ret.sptk.many b0 ;;
    .endp MyFunc#
