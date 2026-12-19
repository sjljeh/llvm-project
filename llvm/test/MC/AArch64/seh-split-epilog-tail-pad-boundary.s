// RUN: llvm-mc -triple=aarch64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --unwind %t.obj | FileCheck %s

// ARM64 MCWin64EH::partitionSegmentsByLength must not drop the 4-byte
// EpilogTailPadBytes when .seh_endepilogue sits at the end of a fragment and
// the epilog terminator (b external_tail / ret) starts the next fragment; the
// segment split must NOT fall at 0xFC008 (between `ldp` at 0xFC004 and
// `b external_tail` at 0xFC008).

// CHECK-NOT: Function: .text +0xFC008 (0xFC008)
// CHECK: EpilogueScopes: 1
// CHECK-NOT: Function: .text +0xFC008 (0xFC008)

.text
.globl big_split_ep
.seh_proc big_split_ep
    stp x29, x30, [sp, #-16]!
    .seh_save_fplr_x 16
    .seh_endprologue
    .p2align 4
    .space 0xfbff4, 0
    .p2align 2
    .seh_startepilogue
    ldp x29, x30, [sp], #16
    .seh_save_fplr_x 16
    .seh_endepilogue
    .p2align 2
    b external_tail
    .space 0x20000, 0
.seh_endproc
