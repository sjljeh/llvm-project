// RUN: llvm-mc -triple thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --unwind %t.obj | FileCheck %s

// Verify ARM32 .seh_handler with %unwind ONLY (no %except) still emits
// unpacked .xdata with ExceptionData=Yes and the handler RVA instead of
// silently discarding the handler via packed .pdata.

// CHECK:      Function: unwind_only_fn
// CHECK:      ExceptionData {
// CHECK:        ExceptionData: Yes
// CHECK:        ExceptionHandler [
// CHECK:          Routine: __CxxFrameHandler4
.text
.syntax unified
.thumb
.globl unwind_only_fn
.thumb_func
unwind_only_fn:
.seh_proc unwind_only_fn
  .seh_handler __CxxFrameHandler4, %unwind
  sub sp, sp, #16
  .seh_stackalloc 16
  .seh_endprologue
  .seh_startepilogue
  add sp, sp, #16
  .seh_stackalloc 16
  bx lr
  .seh_nop
  .seh_endepilogue
  .seh_handlerdata
  .word 0
  .text
.seh_endproc
