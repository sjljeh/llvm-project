// RUN: llvm-mc -triple x86_64-pc-win32 -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --unwind %t.obj | FileCheck %s

.text
.seh_unwindversion 3

// SAVE_XMM128 boundary at 1048560 (0xFFFF0) vs 1048576 (0x100000).
savexmm_boundary:
    .seh_proc savexmm_boundary
    .seh_stackalloc 1048576
    subq $1048576, %rsp
    .seh_savexmm %xmm8, 1048560
    .seh_savexmm %xmm9, 1048576
    .seh_endprologue
    addq $1048576, %rsp
    retq
    .seh_endproc

// CHECK-LABEL: StartAddress: savexmm_boundary
// CHECK:       Prolog [3 ops]:
// CHECK-NEXT:    [0] IP +0x0007: SAVE_XMM128_FAR Reg=XMM9, Disp=0x100000
// CHECK-NEXT:    [1] IP +0x0007: SAVE_XMM128 Reg=XMM8, Disp=0xFFFF0
// CHECK-NEXT:    [2] IP +0x0000: ALLOC_HUGE Size=0x100000
