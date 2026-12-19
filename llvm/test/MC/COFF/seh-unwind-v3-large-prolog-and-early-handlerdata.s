# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t.dir/large_prolog.s -o %t.large.obj
# RUN: llvm-readobj -u %t.large.obj | FileCheck %s --check-prefix=LARGE
# RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t.dir/early_hd.s -o %t.early.obj
# RUN: llvm-readobj -u %t.early.obj | FileCheck %s --check-prefix=EARLY

# LARGE: Version: 3
# LARGE: Flags [ (0x8)
# LARGE:   Large (0x8)
# LARGE: ]
# LARGE: SizeOfProlog: 0x128

# EARLY: StartAddress: early_hd_v3 (0x0)
# EARLY: EndAddress: early_hd_v3 +0x6F
# EARLY: Version: 3
# EARLY: EpilogOffset: -0x6
# EARLY: Handler: __C_specific_handler
# EARLY: StartAddress: early_hd_v3 +0x6F
# EARLY: EndAddress: early_hd_v3 +0x9CAF
# EARLY: Version: 3
# EARLY: ChainInfo (0x4)
# EARLY: Chained {

#--- large_prolog.s
.text
.globl large_prolog_v3
.seh_proc large_prolog_v3
.seh_unwindversion 3
large_prolog_v3:
  pushq %rbx
  .seh_pushreg %rbx
  .p2align 4
  .space 280, 0x90
  .seh_endprologue
  .seh_startepilogue
  popq %rbx
  .seh_pushreg %rbx
  .seh_endepilogue
  retq
.seh_endproc

#--- early_hd.s
.text
.globl early_hd_v3
.seh_proc early_hd_v3
.seh_unwindversion 3
early_hd_v3:
  pushq %rbx
  .seh_pushreg %rbx
  subq $32, %rsp
  .seh_stackalloc 32
  .seh_endprologue
  .space 100, 0x90
  .seh_startepilogue
  addq $32, %rsp
  .seh_stackalloc 32
  popq %rbx
  .seh_pushreg %rbx
  .seh_endepilogue
  retq
  .seh_handler __C_specific_handler, @unwind, @except
  .seh_handlerdata
  .long 0
  .text
  .space 40000, 0x90
.seh_endproc
