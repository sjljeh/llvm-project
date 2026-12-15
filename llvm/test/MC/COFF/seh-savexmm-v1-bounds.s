// RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --unwind %t.obj | FileCheck %s

// Verify V1/V2 UOP_SaveXMM128 does not truncate offsets in [524288, 1048560].
.text
.globl f_xmm
.seh_proc f_xmm
f_xmm:
  subq $16, %rsp
  .seh_stackalloc 16
  .seh_savexmm %xmm6, 524272
  .seh_savexmm %xmm7, 524288
  .seh_savexmm %xmm8, 1048560
  .seh_savexmm %xmm9, 1048576
  .seh_endprologue
  addq $16, %rsp
  ret
.seh_endproc

// CHECK-LABEL: StartAddress: f_xmm
// CHECK:       SAVE_XMM128_FAR reg=XMM9, offset=0x100000
// CHECK-NEXT:  SAVE_XMM128 reg=XMM8, offset=0xFFFF0
// CHECK-NEXT:  SAVE_XMM128 reg=XMM7, offset=0x80000
// CHECK-NEXT:  SAVE_XMM128 reg=XMM6, offset=0x7FFF0
