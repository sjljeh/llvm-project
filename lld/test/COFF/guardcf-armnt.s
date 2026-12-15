# REQUIRES: arm
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple thumbv7-windows-msvc -filetype=obj -o %t.dir/main.obj %t.dir/main.s
# RUN: llvm-mc -triple thumbv7-windows-msvc -filetype=obj -o %t.dir/nocf.obj %t.dir/nocf.s
# RUN: lld-link -machine:arm -out:%t.dir/out.exe -entry:main -guard:cf -opt:ref,noicf \
# RUN:     %t.dir/main.obj %t.dir/nocf.obj
# RUN: llvm-readobj --coff-load-config %t.dir/out.exe | FileCheck %s

# Verify that ARMNT GuardFidTable and GuardLongJumpTargetTable entries have
# Thumb bit 0 set, and that direct-called helpers in non-CFG objects are not
# added to GuardFidTable.
# CHECK: GuardFidTable [
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+}}1
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+}}1
# CHECK-NEXT: ]
# CHECK: GuardLJmpTable [
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+[13579BDFbdf]}}
# CHECK-NEXT: ]

#--- main.s
        .syntax unified
        .thumb

        .def "@feat.00"; .scl 3; .type 0; .endef
        .globl "@feat.00"
"@feat.00" = 0x800

        .section .rdata,"dr"
        .p2align 2
        .globl _load_config_used
_load_config_used:
        .long 192
        .fill 76, 1, 0
        .long __guard_fids_table
        .long __guard_fids_count
        .long __guard_flags
        .fill 12, 1, 0
        .long __guard_iat_table
        .long __guard_iat_count
        .long __guard_longjmp_table
        .long __guard_longjmp_count
        .fill 72, 1, 0

        .section .gfids$y,"dr"
        .symidx addr_taken

        .section .gljmp$y,"dr"
        .symidx ljmp_target

        .section .text,"rx"
        .p2align 4
        .globl main
        .def main; .scl 2; .type 32; .endef
        .thumb_func
main:
        push {r7, lr}
        bl nocf_caller
        nop
ljmp_target:
        pop {r7, pc}

        .p2align 4
        .globl addr_taken
        .def addr_taken; .scl 2; .type 32; .endef
        .thumb_func
addr_taken:
        bx lr

#--- nocf.s
        .syntax unified
        .thumb
        .section .text,"rx"
        .p2align 2
        .globl nocf_caller
        .def nocf_caller; .scl 2; .type 32; .endef
        .thumb_func
nocf_caller:
        push {lr}
        bl direct_only_helper
        pop {pc}

        .p2align 2
        .globl direct_only_helper
        .def direct_only_helper; .scl 2; .type 32; .endef
        .thumb_func
direct_only_helper:
        bx lr
