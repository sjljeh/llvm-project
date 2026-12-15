# REQUIRES: arm
# RUN: llvm-mc -triple thumbv7-windows-msvc -filetype=obj -o %t.obj %s
# RUN: lld-link -machine:arm -out:%t.exe -entry:main -functionpadmin:8 -opt:ref,noicf %t.obj
# RUN: llvm-readobj --symbols %t.exe | FileCheck %s

# Verify that /functionpadmin:8 pads ARMNT functions (helper starts at 0x1000
# + 8 bytes padding -> 0x1008; main starts after helper + 8 bytes padding).
# RUN: llvm-objdump -d --start-address=0x401000 --stop-address=0x401020 %t.exe | FileCheck --check-prefix=DISASM %s

# DISASM: 401008: f000 f806 bl 0x401018
# DISASM: 401018: 2000 movs r0, #0x0
# CHECK: Format: COFF-ARM

        .syntax unified
        .thumb

        .section .text$mn,"rx",one_only,main
        .p2align 2
        .globl main
        .def main; .scl 2; .type 32; .endef
        .thumb_func
main:
        bl helper
        bx lr

        .section .text$mn,"rx",one_only,helper
        .p2align 2
        .globl helper
        .def helper; .scl 2; .type 32; .endef
        .thumb_func
helper:
        movs r0, #0
        bx lr
