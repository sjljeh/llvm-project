# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# Verify GuardCFFunctionTable and GuardEHContinuationTable are 4-byte aligned
# even when preceded by odd-sized .rdata data.
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf /guard:ehcont /out:%t.exe %t.obj
# RUN: llvm-readobj --coff-load-config %t.exe | FileCheck %s

# CHECK:      LoadConfig [
# CHECK:        GuardCFFunctionTable: 0x14000{{[0-9A-F]*[048C]$}}
# CHECK-NEXT:   GuardCFFunctionCount: 2
# CHECK:        GuardEHContinuationTable: 0x14000{{[0-9A-F]*[048C]$}}
# CHECK-NEXT:   GuardEHContinuationCount: 1

        .def     @feat.00;
        .scl    3;
        .type   0;
        .endef
        .globl  @feat.00
@feat.00 = 0x4800

        .text
        .def     main; .scl 2; .type 32; .endef
        .globl  main
        .p2align 4, 0x90
main:
        leaq    odd_str(%rip), %rax
        retq

        .def     target_fn; .scl 2; .type 32; .endef
        .globl  target_fn
        .p2align 4, 0x90
target_fn:
        retq

        .section .gfids$y,"dr"
        .symidx target_fn

        .section .gehcont$y,"dr"
        .symidx target_fn

        .section .rdata,"dr"
        .p2align 3
        .globl _load_config_used
_load_config_used:
        .long 312
        .fill 124, 1, 0
        .quad __guard_fids_table
        .quad __guard_fids_count
        .long __guard_flags
        .fill 12, 1, 0
        .quad __guard_iat_table
        .quad __guard_iat_count
        .quad __guard_longjmp_table
        .quad __guard_longjmp_count
        .fill 72, 1, 0
        .quad __guard_eh_cont_table
        .quad __guard_eh_cont_count
        .fill 32, 1, 0

# Odd-length trailing data in .rdata to force an odd end offset right before
# the linker-synthesized RVATableChunk and RVAFlagTableChunk.
odd_str:
        .byte 0x41, 0x42, 0x00
