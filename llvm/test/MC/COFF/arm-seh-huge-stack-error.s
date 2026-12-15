@ RUN: rm -rf %t && split-file %s %t
@ RUN: not llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t/huge.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=HUGE
@ RUN: not llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t/unaligned.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=UNALIGNED
@ RUN: not llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t/trunc64.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=TRUNC64

@ HUGE: error: stack allocation size exceeds ARMNT 24-bit unwind limit
@ UNALIGNED: error: stack allocation size must be a non-negative multiple of 4
@ TRUNC64: error: stack allocation size exceeds ARMNT 24-bit unwind limit

@--- huge.s
        .syntax unified
        .thumb
        .text
        .globl f
        .thumb_func
f:
        .seh_proc f
        sub.w sp, sp, #0x4600000
        .seh_stackalloc_w 73400320
        .seh_endprologue
        add.w sp, sp, #0x4600000
        bx lr
        .seh_endproc

@--- unaligned.s
        .syntax unified
        .thumb
        .text
        .globl f_unaligned
        .thumb_func
f_unaligned:
        .seh_proc f_unaligned
        sub sp, #4
        .seh_stackalloc 0xFFFFFF
        .seh_endprologue
        bx lr
        .seh_endproc

@--- trunc64.s
        .syntax unified
        .thumb
        .text
        .globl f_trunc64
        .thumb_func
f_trunc64:
        .seh_proc f_trunc64
        sub sp, #4
        .seh_stackalloc 0x100000004
        .seh_endprologue
        bx lr
        .seh_endproc
