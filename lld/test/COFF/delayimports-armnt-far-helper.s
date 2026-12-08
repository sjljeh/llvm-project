// REQUIRES: arm
// RUN: split-file %s %t.dir
// RUN: llvm-mc -filetype=obj -triple=thumbv7-windows %t.dir/near.s -o %t.near.obj
// RUN: lld-link %t.near.obj %p/Inputs/library.lib /subsystem:console \
// RUN:   /entry:main /delayload:library.dll /out:%t.near.exe
// RUN: llvm-objdump --no-print-imm-hex -d %t.near.exe --start-address=0x401000 \
// RUN:   --stop-address=0x401050 | FileCheck %s --check-prefix=NEAR
// RUN: lld-link -lldmingw %t.near.obj %p/Inputs/library.lib /subsystem:console \
// RUN:   /entry:main /delayload:library.dll /out:%t.mingw.exe
// RUN: llvm-objdump --no-print-imm-hex -d %t.mingw.exe --start-address=0x1501010 \
// RUN:   --stop-address=0x1501050 | FileCheck %s --check-prefix=MINGW
// RUN: llvm-mc -filetype=obj -triple=thumbv7-windows %t.dir/far.s -o %t.far.obj
// RUN: lld-link %t.far.obj %p/Inputs/library.lib /subsystem:console \
// RUN:   /entry:main /delayload:library.dll /out:%t.far.exe
// RUN: llvm-objdump --no-print-imm-hex -d %t.far.exe --start-address=0x401000 \
// RUN:   --stop-address=0x401050 | FileCheck %s --check-prefix=FAR
// RUN: llvm-readobj --unwind %t.far.exe | FileCheck %s --check-prefix=FAR-UNWIND

// In default link.exe layout, delay-load tail merge sits in .text$mn (before
// .text$z), so __delayLoadHelper2 in .text is within BL range (matching VS2022
// link.exe). When __delayLoadHelper2 is placed >16 MiB away (in .text$zz),
// TailMergeChunkARM dynamically extends to MOVW/MOVT + BLX with matching
// 44-byte unwind info.

// NEAR:      push.w {r0, r1, r2, r3, r11, lr}
// NEAR:      bl 0x40100c

// MINGW:      push.w {r0, r1, r2, r3, r11, lr}
// MINGW:      movw r2, #4109
// MINGW-NEXT: movt r2, #64
// MINGW-NEXT: blx r2

// FAR:      push.w {r0, r1, r2, r3, r11, lr}
// FAR:      movw r2,
// FAR-NEXT: movt r2,
// FAR-NEXT: blx r2

// FAR-UNWIND: FunctionLength: 44

//--- near.s
    .syntax unified
    .text
    .globl main
    .def main; .scl 2; .type 32; .endef
main:
    movw r0, :lower16:__imp_function
    movt r0, :upper16:__imp_function
    ldr r0, [r0]
    bx r0

    .globl __delayLoadHelper2
    .def __delayLoadHelper2; .scl 2; .type 32; .endef
__delayLoadHelper2:
    bx lr

    .section .text$z, "xr"
    .space 0x1100000

//--- far.s
    .syntax unified
    .text
    .globl main
    .def main; .scl 2; .type 32; .endef
main:
    movw r0, :lower16:__imp_function
    movt r0, :upper16:__imp_function
    ldr r0, [r0]
    bx r0

    .section .text$z, "xr"
    .space 0x1100000

    .section .text$zz, "xr"
    .globl __delayLoadHelper2
    .def __delayLoadHelper2; .scl 2; .type 32; .endef
__delayLoadHelper2:
    bx lr
