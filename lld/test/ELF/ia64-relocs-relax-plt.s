// REQUIRES: ia64
// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.o
// RUN: ld.lld -m elf64_ia64 -e _start --defsym=ext_plt_fn=helper %t.o -o %t.out
// RUN: llvm-readobj --file-headers --program-headers --unwind %t.out | FileCheck %s --check-prefix=EXEC
// RUN: llvm-objdump -d %t.out | FileCheck %s --check-prefix=RELAX
// RUN: ld.lld -m elf64_ia64 -shared %t.o -o %t.so
// RUN: llvm-readobj --dynamic-table --relocations %t.so | FileCheck %s --check-prefix=DSO

    .section .sdata, "aws", @progbits
    .align 8
    .local local_svar
local_svar:
    data8 0x1122334455667788

    .text
    .align 16
    .global helper
    .type helper, @function
    .proc helper
helper:
    .prologue
    .body
    mov r8 = 7 ;;
    br.ret.sptk.many b0 ;;
    .endp helper

    .global _start
    .type _start, @function
    .proc _start
_start:
    .prologue
    .save ar.pfs, r35
    alloc r35 = ar.pfs, 0, 4, 0, 0
    .save rp, r34
    mov r34 = b0 ;;
    .body
    addl r14 = @ltoffx(local_svar#), gp ;;
    ld8.mov r15 = [r14], local_svar# ;;
    addl r16 = @ltoffx(local_svar#), gp ;;
    ld8.mov r16 = [r16], local_svar# ;;
    addl r17 = @ltoff(@fptr(helper#)), gp ;;
    br.call.sptk.many b0 = ext_plt_fn# ;;
    mov b0 = r34
    mov ar.pfs = r35 ;;
    br.ret.sptk.many b0 ;;
    .endp _start

// EXEC: Format: elf64-ia64-little
// EXEC: Machine: EM_IA_64 (0x32)
// EXEC: EF_IA_64_ABI64 (0x10)
// EXEC: Type: PT_IA_64_UNWIND (0x70000001)
// EXEC: FunctionName: helper
// EXEC: FunctionName: _start

// RELAX: <_start>:
// RELAX: addl r14 = {{.*}}, r1 ;;
// RELAX-NEXT: mov	r15 = r14
// RELAX: addl r16 = {{.*}}, r1 ;;
// RELAX-NEXT: nop.m 0x0

// DSO: IA_64_PLT_RESERVE
// DSO: PLTGOT
// DSO: R_IA_64_FPTR64LSB helper 0x0
// DSO: R_IA_64_IPLTLSB ext_plt_fn 0x0
