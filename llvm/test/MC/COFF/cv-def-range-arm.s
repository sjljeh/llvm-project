@ RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj
@ RUN: llvm-readobj --codeview %t.obj | FileCheck %s

@ Verify that .cv_def_range accepts '$'-prefixed internal labels ($M...) on
@ Windows ARM32, where AllowDollarAtStartOfIdentifier is false.
@ CHECK: DefRangeRegisterSym {
@ CHECK:   Register: {{.*}}(0xA)
@ CHECK:   Range: 0x2
@ CHECK: }

        .syntax unified
        .thumb
        .text
        .p2align 1
        .globl f
        .thumb_func
f:
$Mfunc_begin0:
        bx lr
$Mfunc_end0:

        .section .debug$S,"dr"
        .p2align 2
        .long 4
        .long 241
        .long $Mtmp1-$Mtmp0
$Mtmp0:
        .short $Mtmp3-$Mtmp2
$Mtmp2:
        .short 4423
        .long 0
        .long 0
        .long 0
        .long $Mfunc_end0-$Mfunc_begin0
        .long 0
        .long 0
        .long 0
        .secrel32 $Mfunc_begin0
        .secidx $Mfunc_begin0
        .byte 0
        .asciz "f"
        .p2align 2
$Mtmp3:
        .short $Mtmp5-$Mtmp4
$Mtmp4:
        .short 4414
        .long 116
        .short 0
        .asciz "x"
        .p2align 2
$Mtmp5:
        .cv_def_range $Mfunc_begin0 $Mfunc_end0, reg, 10
        .short 2
        .short 4431
$Mtmp1:
        .p2align 2
