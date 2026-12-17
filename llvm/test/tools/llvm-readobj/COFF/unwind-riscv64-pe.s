// REQUIRES: riscv-registered-target
// RUN: llvm-mc -triple=riscv64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: lld-link /machine:riscv64 /subsystem:console /entry:main /nodefaultlib /opt:noref /debug:symtab %t.obj /out:%t.exe
// RUN: llvm-readobj --unwind %t.exe | FileCheck %s
// RUN: lld-link /machine:riscv64 /subsystem:console /entry:main /nodefaultlib /opt:noref /debug:symtab /merge:.pdata=.rdata %t.obj /out:%t.merged.exe
// RUN: llvm-readobj --unwind %t.merged.exe | FileCheck %s

// Verify llvm-readobj --unwind on linked PE32+ images (including merged .pdata)
// reads IMAGE_DIRECTORY_ENTRY_EXCEPTION, resolves handler names without COFF
// relocations, and decodes ScopeTable, FuncInfo, GSHandlerData (+GS_HAS_ALIGN),
// and END_CHAIN parent .pdata RVA.

// CHECK:      Function: seh_fn
// CHECK:      Routine: __C_specific_handler
// CHECK:      ScopeTable {
// CHECK:        Count: 1
// CHECK:      Function: fh4_gs_fn
// CHECK:      Routine: __GSHandlerCheck_EH4
// CHECK:      FuncInfo: fh4_info
// CHECK:      GSHandlerData: 0xFFFFFFE3
// CHECK:      Function: gs_align_fn
// CHECK:      Routine: __GSHandlerCheck
// CHECK:      GSHandlerData: 0x57
// CHECK:      GSAlignedBaseOffset: 0xFFFFFF80
// CHECK:      GSStackAlignment: 64
// CHECK:      Function: chain_child
// CHECK:      END_CHAIN
// CHECK:      ChainedParent: 0x{{[0-9A-F]+}}

.text
.globl main
.globl __C_specific_handler
.globl __GSHandlerCheck
.globl __GSHandlerCheck_EH4

main:
  ret
__C_specific_handler:
  ret
__GSHandlerCheck:
  ret
__GSHandlerCheck_EH4:
  ret

.globl seh_fn
seh_fn:
.seh_proc seh_fn
  .seh_handler __C_specific_handler, @unwind, @except
  addi sp, sp, -16
  .seh_stackalloc_c 16
  .seh_endprologue
.Lseh_begin:
  nop
.Lseh_end:
  .seh_startepilogue
  addi sp, sp, 16
  .seh_stackalloc_c 16
  ret
  .seh_nop_c
  .seh_endepilogue
  .seh_handlerdata
  .word 1
  .word .Lseh_begin@IMGREL
  .word .Lseh_end@IMGREL
  .word 1
  .word .Lseh_end@IMGREL
  .text
.seh_endproc

.globl fh4_gs_fn
fh4_gs_fn:
.seh_proc fh4_gs_fn
  .seh_handler __GSHandlerCheck_EH4, @unwind, @except
  addi sp, sp, -16
  .seh_stackalloc_c 16
  .seh_endprologue
  .seh_startepilogue
  addi sp, sp, 16
  .seh_stackalloc_c 16
  ret
  .seh_nop_c
  .seh_endepilogue
  .seh_handlerdata
  .word fh4_info@IMGREL
  .word 0xFFFFFFE3
  .text
.seh_endproc

.globl gs_align_fn
gs_align_fn:
.seh_proc gs_align_fn
  .seh_handler __GSHandlerCheck, @unwind, @except
  addi sp, sp, -16
  .seh_stackalloc_c 16
  .seh_endprologue
  .seh_startepilogue
  addi sp, sp, 16
  .seh_stackalloc_c 16
  ret
  .seh_nop_c
  .seh_endepilogue
  .seh_handlerdata
  .word 0x57
  .word -128
  .word 64
  .text
.seh_endproc

.globl chain_parent
chain_parent:
.seh_proc chain_parent
  addi sp, sp, -16
  .seh_stackalloc_c 16
  .seh_endprologue
  .seh_startepilogue
  addi sp, sp, 16
  .seh_stackalloc_c 16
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

.section .rdata,"dr"
.globl fh4_info
fh4_info:
  .word 0
