# REQUIRES: x86

# Make a DLL that exports exportfn1 by ordinal only (NONAME).
# RUN: yaml2obj %p/Inputs/export.yaml -o %t-exp.obj
# RUN: lld-link /out:%t-exp.dll /dll %t-exp.obj /export:exportfn1,@1,NONAME /implib:%t-exp.lib

# Make an object file that takes the address of __imp_exportfn1 (in .giats$y).
# RUN: llvm-mc -triple x86_64-windows-msvc %s -filetype=obj -o %t.obj

# Verify that the ordinal-only delay-load thunk is added to the GFIDs table and
# 16-byte aligned (same as named delay-load imports).
# RUN: lld-link %t.obj -guard:cf -entry:main -out:%t-delay.exe %t-exp.lib \
# RUN:   -alternatename:__delayLoadHelper2=main -delayload:%basename_t.tmp-exp.dll
# RUN: llvm-readobj --coff-load-config --coff-imports %t-delay.exe | FileCheck %s

# CHECK:      DelayImport {
# CHECK:        Symbol:  (1)
# CHECK-NEXT:   Address: 0x14000{{.*}}0
# CHECK:      LoadConfig [
# CHECK:        GuardCFFunctionCount: 2
# CHECK:        GuardAddressTakenIatEntryCount: 1
# CHECK:      ]
# CHECK:      GuardFidTable [
# CHECK-NEXT:   0x14000{{.*}}0
# CHECK-NEXT:   0x14000{{.*}}0
# CHECK-NEXT: ]
# CHECK:      GuardIatTable [
# CHECK-NEXT:   0x14000{{.*}}0
# CHECK-NEXT: ]

        .def     @feat.00;
        .scl    3;
        .type   0;
        .endef
        .globl  @feat.00
@feat.00 = 0x00000800

        .text
        .globl main
main:
        movq __imp_exportfn1(%rip), %rax
        retq

        .section .rdata,"dr"
        .globl _load_config_used
        .p2align 3
_load_config_used:
        .long 256
        .fill 124, 1, 0
        .quad __guard_fids_table
        .quad __guard_fids_count
        .long __guard_flags
        .fill 12, 1, 0
        .quad __guard_iat_table
        .quad __guard_iat_count
        .fill 80, 1, 0

        .section .gfids$y,"dr"
        .symidx main

        .section .giats$y,"dr"
        .symidx __imp_exportfn1
