// RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --unwind %t.obj | FileCheck %s

// ARM32 checkARMPackedEpilog must require total unwind codes <= 60
// bytes (15 4-byte CodeWords, the 4-bit field limit), not <= 63. When
// CodeWords == 16 (62 bytes), EpiloguePacked (E) must be No (0), never Yes
// alongside an extended header word.

// CHECK: RuntimeFunction {
// CHECK:   ExceptionData {
// CHECK:     EpiloguePacked: No
// CHECK:     ByteCodeLength: 64
// CHECK:   }
// CHECK: }

.syntax unified
.thumb
.text
.globl arm32_e62
.thumb_func
arm32_e62:
.seh_proc arm32_e62
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    sub.w sp, sp, #4096
    .seh_stackalloc_w 65536
    .seh_endprologue
    nop
    .seh_startepilogue
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    add.w sp, sp, #4096
    .seh_stackalloc_w 65540
    bx lr
    .seh_nop
    .seh_endepilogue
.seh_endproc
