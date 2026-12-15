# REQUIRES: arm
# RUN: llvm-mc -triple thumbv7-windows-msvc -filetype=obj -o %t.obj %s
# RUN: lld-link -machine:arm -out:%t.exe -entry:main -functionpadmin:8 -opt:ref,noicf %t.obj
# RUN: llvm-readobj --symbols %t.exe | FileCheck %s

# Reject :0 on ARMNT.
# RUN: not lld-link -machine:arm -out:%t0.exe -entry:main -functionpadmin:0 %t.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=ERR0 %s
# RUN: not lld-link -machine:arm -out:%t0e.exe -entry:main -exportpadmin:0 %t.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=EERR0 %s
# ERR0: error: /functionpadmin: invalid argument for this machine: 0
# EERR0: error: /exportpadmin: invalid argument for this machine: 0

# Odd padding value on 1-byte-aligned Thumb section still keeps >=2-byte alignment
# (map address is even, not odd +5), and /functionpadmin:2 on a 2-byte-aligned
# Thumb section preserves 2-byte alignment (does not force 4-byte alignment).
# RUN: lld-link -machine:arm -dll -noentry -export:odd_fn -functionpadmin:5 -opt:noref \
# RUN:   -out:%t5.dll -map:%t5.map %t.obj
# RUN: FileCheck --check-prefix=ODD5 %s < %t5.map
# ODD5: {{[0-9a-f]+}}:{{[0-9a-f]+[02468ace]}}       odd_fn
# RUN: lld-link -machine:arm -dll -noentry -export:odd_fn -functionpadmin:2 -opt:ref \
# RUN:   -out:%t2.dll -map:%t2.map %t.obj
# RUN: FileCheck --check-prefix=THUMB2 %s < %t2.map
# THUMB2: {{[0-9a-f]+}}:00000002       odd_fn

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

        .section .text$odd,"rx"
        .globl odd_fn
        .def odd_fn; .scl 2; .type 32; .endef
        .thumb_func
odd_fn:
        bx lr
