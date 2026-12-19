// RUN: split-file %s %t
// RUN: not llvm-mc -triple=riscv64-pc-windows-msvc -filetype=obj %t/too_big.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-BIG
// RUN: not llvm-mc -triple=riscv64-pc-windows-msvc -filetype=obj %t/illegal_512.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-512
// RUN: llvm-mc -triple=riscv64-pc-windows-msvc -filetype=obj %t/valid_edge.s -o %t/valid_edge.obj
// RUN: llvm-readobj --unwind --relocations %t/valid_edge.obj | FileCheck %s --check-prefix=VALID

//--- too_big.s
// ERR-BIG: error: Function huge_fn length (524298 bytes) exceeds maximum RISC-V64 SEH unwind record size of 524286 bytes
// ERR-BIG-NOT: assembler label
.text
.globl huge_fn
huge_fn:
.seh_proc huge_fn
  addi sp, sp, -16
  .seh_stackalloc_c 16
  .seh_endprologue
  .space 524292, 0
  .seh_startepilogue
  addi sp, sp, 16
  .seh_stackalloc_c 16
  ret
  .seh_nop_c
  .seh_endepilogue
.seh_endproc

//--- illegal_512.s
// ERR-512: error: .seh_stackalloc_c size in epilogue must be in [16, 496]
.text
.globl bad_epilog_512
bad_epilog_512:
.seh_proc bad_epilog_512
  addi sp, sp, -512
  .seh_stackalloc_c 512
  .seh_endprologue
  .seh_startepilogue
  addi sp, sp, 512
  .seh_stackalloc_c 512
  ret
  .seh_nop_c
  .seh_endepilogue
.seh_endproc

//--- valid_edge.s
// Verify:
// 1. .seh_stackalloc 2048 in prologue uses ALLOC_M w=0 (4B) matching `addi sp, sp, -2048`.
// 2. .seh_add_fp 2048 uses ADD_FP w=0 (4B) while .seh_add_fp_w 2048 uses ADD_FP w=1 (8B).
// 3. .seh_end_chain emits a relocation to the parent's .pdata entry (not .text!).
//
// VALID:      Section ({{[0-9]+}}) .xdata {
// VALID:      IMAGE_REL_RISCV64_ADDR32NB .pdata
// VALID:      Function: .text (0x0)
// VALID:      ADD_FP 2048 (w=1)
// VALID:      ADD_FP 2048 (w=0)
// VALID:      ALLOC_M 2048 (w=0)
// VALID:      END_CHAIN
// VALID:      ChainedParent: .pdata +0x8 (0x8)
.text
.globl alloc_2048_and_addfp
alloc_2048_and_addfp:
.seh_proc alloc_2048_and_addfp
  addi sp, sp, -2048
  .seh_stackalloc 2048
  sub s0, sp, t1
  .seh_add_fp 2048
  lui t1, 32
  sub s0, sp, t1
  .seh_add_fp_w 2048
  .seh_endprologue
  .seh_startepilogue
  lui t1, 32
  .seh_nop
  sub sp, sp, t1
  .seh_stackalloc_chkstk 2048
  ret
  .seh_nop_c
  .seh_endepilogue
.seh_endproc

.globl chain_parent
chain_parent:
.seh_proc chain_parent
  addi sp, sp, -32
  .seh_stackalloc_c 32
  sd s0, 16(sp)
  .seh_save_reg_c fp, 16
  sd ra, 24(sp)
  .seh_save_reg_c ra, 24
  .option push
  .option exact
  addi s0, sp, 16
  .option pop
  .seh_add_fp 16
  .seh_endprologue
  .seh_startepilogue
  ld ra, 24(sp)
  .seh_save_reg_c ra, 24
  ld s0, 16(sp)
  .seh_save_reg_c fp, 16
  addi sp, sp, 32
  .seh_stackalloc_c 32
  ret
  .seh_nop_c
  .seh_endepilogue
.seh_endproc

.globl chain_child
chain_child:
.seh_proc chain_child
  .seh_end_chain chain_parent
  .seh_endprologue
  .seh_startepilogue
  ret
  .seh_nop_c
  .seh_endepilogue
.seh_endproc
