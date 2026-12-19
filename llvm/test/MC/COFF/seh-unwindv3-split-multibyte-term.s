# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t/split9.s -o %t/split9.obj
# RUN: llvm-readobj --unwind %t/split9.obj | FileCheck %s --check-prefix=SPLIT9
# RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t/split32k.s -o %t/split32k.obj
# RUN: llvm-readobj --unwind %t/split32k.obj | FileCheck %s --check-prefix=SPLIT32K

# Verify Win64 Unwind V3 fragment auto-splitting never hardcodes a 1-byte
# terminator adjustment and preserves multi-byte epilogue terminators
# (such as 5-byte `jmp ext_tail` and 3-byte `retq $16`) intact within their
# owning fragment.

# SPLIT9:      StartAddress: v3_split_jmp (0x0)
# SPLIT9-NEXT: EndAddress: v3_split_jmp +0x4B
# SPLIT9:      Version: 3
# SPLIT9:      NumberOfEpilogs: 7
# SPLIT9:      StartAddress: v3_split_jmp +0x4B
# SPLIT9-NEXT: EndAddress: v3_split_jmp +0x5F
# SPLIT9:      Version: 3
# SPLIT9:      NumberOfEpilogs: 2

# SPLIT32K:      StartAddress: v3_far_jmp (0x0)
# SPLIT32K-NEXT: EndAddress: v3_far_jmp +0xF
# SPLIT32K:      Version: 3
# SPLIT32K:      EpilogOffset: -0xA
# SPLIT32K:      StartAddress: v3_far_jmp +0xF
# SPLIT32K-NEXT: EndAddress: v3_far_jmp +0x88CF
# SPLIT32K:      Version: 3
# SPLIT32K:      EpilogOffset: -0x8

#--- split9.s
.text
.globl v3_split_jmp
.extern ext_tail
.seh_proc v3_split_jmp
.seh_unwindversion 3
v3_split_jmp:
  pushq %rbx
  .seh_pushreg %rbx
  subq $32, %rsp
  .seh_stackalloc 32
  .seh_endprologue
  .rept 9
  .seh_startepilogue
  addq $32, %rsp
  .seh_stackalloc 32
  popq %rbx
  .seh_pushreg %rbx
  .seh_endepilogue
  jmp ext_tail
  .endr
.seh_endproc

#--- split32k.s
.text
.globl v3_far_jmp
.extern ext_tail
.seh_proc v3_far_jmp
.seh_unwindversion 3
v3_far_jmp:
  pushq %rbx
  .seh_pushreg %rbx
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  .seh_startepilogue
  addq $40, %rsp
  .seh_stackalloc 40
  popq %rbx
  .seh_pushreg %rbx
  .seh_endepilogue
  jmp ext_tail
  .space 35000, 0x90
  .seh_startepilogue
  addq $40, %rsp
  .seh_stackalloc 40
  popq %rbx
  .seh_pushreg %rbx
  .seh_endepilogue
  retq $16
.seh_endproc
