@ RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj
@ RUN: llvm-readobj --unwind %t.obj | FileCheck %s

@ Verify that functions larger than 524,286 bytes (0x3FFFF * 2) are split into
@ multiple .pdata/.xdata segments with Fragment: true on continuation segments.
@ CHECK: RuntimeFunction {
@ CHECK:   Function: huge_fn (0x0)
@ CHECK:   FunctionLength: 524284
@ CHECK:   Fragment: No
@ CHECK: }
@ CHECK: RuntimeFunction {
@ CHECK:   Function: huge_fn +0x7FFFC (0x7FFFC)
@ CHECK:   FunctionLength: 5724
@ CHECK:   Fragment: Yes
@ CHECK: }

        .syntax unified
        .thumb
        .text
        .p2align 2
        .globl huge_fn
        .thumb_func
huge_fn:
        .seh_proc huge_fn
        push.w {r4, lr}
        .seh_save_regs_w {r4, lr}
        .seh_endprologue
        .space 530000, 0
        .seh_startepilogue
        pop.w {r4, pc}
        .seh_save_regs_w {r4, lr}
        .seh_endepilogue
        .seh_endproc
