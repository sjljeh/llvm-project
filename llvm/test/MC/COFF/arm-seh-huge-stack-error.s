@ RUN: not llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s -o /dev/null 2>&1 | FileCheck %s

@ CHECK: error: stack allocation size exceeds ARMNT 24-bit unwind limit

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
