# REQUIRES: x86-registered-target, arm-registered-target
# RUN: split-file %s %t.dir

# x64 Unwind V1: >255 unwind code slots must report an error instead of
# truncating CountOfUnwindCodes modulo 256.
# RUN: not llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t.dir/x64_v1.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=X64
# x64 Unwind V2: >255 unwind code slots must also report an error (before any uint8_t wrap).
# RUN: not llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t.dir/x64_v2.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=X64
# X64: error: Too many unwind codes

# ARMNT: epilogue start index > 255 must report an error instead of truncating
# modulo 256 into the 8-bit EpilogueStartIndex header field.
# RUN: not llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t.dir/arm32_epidx.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM32-EP
# ARM32-EP: error: Epilogue start index exceeds 8-bit ARMNT .xdata limit

#--- x64_v1.s
.text
.globl x64_u8ovf_v1
.seh_proc x64_u8ovf_v1
x64_u8ovf_v1:
  .rept 90
  nop
  .seh_stackalloc 600000
  .endr
  .seh_endprologue
  ret
.seh_endproc

#--- x64_v2.s
.text
.seh_unwindversion 2
.globl x64_u8ovf_v2
.seh_proc x64_u8ovf_v2
x64_u8ovf_v2:
  .rept 90
  nop
  .seh_stackalloc 600000
  .endr
  .seh_endprologue
  .seh_startepilogue
  .seh_endepilogue
  ret
.seh_endproc

#--- arm32_epidx.s
.syntax unified
.thumb
.text
.globl a32_epovf
.thumb_func
.seh_proc a32_epovf
a32_epovf:
  .rept 90
  subw sp, sp, #4092
  .seh_stackalloc_w 4092
  ldr.w r12, [sp]
  .seh_nop_w
  .endr
  .seh_endprologue
  .seh_startepilogue
  bx lr
  .seh_nop
  .seh_endepilogue
.seh_endproc
