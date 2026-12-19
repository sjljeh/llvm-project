; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-pc-windows-msvc -O0 < %s | FileCheck %s

declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @may_throw()
declare void @touch(ptr)
declare void @many_args(i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32)

; When a parent function contains a dynamic alloca, hasReservedCallFrame() is
; false for the MachineFunction, but Win64 EH funclets never execute dynamic
; allocas and always pre-allocate MaxCallFrameSize in their prologue. Verify
; that no post-prologue sub sp / add sp call-frame adjustments are emitted
; inside either single-block or multi-block funclets.

; CHECK-LABEL: "?catch${{[0-9]+}}@?0?test_catch_alloca_call@4HA":
; CHECK:       .seh_proc
; CHECK:       sub sp, sp, #32
; CHECK-NEXT:  .seh_stackalloc 32
; CHECK:       .seh_endprologue
; CHECK-NOT:   sub sp, sp
; CHECK-NOT:   add sp, sp
; CHECK:       bl many_args
; CHECK-NOT:   sub sp, sp
; CHECK-NOT:   add sp, sp
; CHECK:       .seh_startepilogue
; CHECK:       add sp, sp, #32
; CHECK-NEXT:  .seh_stackalloc 32
; CHECK:       .seh_endepilogue
; CHECK-NEXT:  ret

define void @test_catch_alloca_call(i32 %n, i1 %cond) personality ptr @__CxxFrameHandler3 {
entry:
  %sz = add i32 %n, 16
  %buf = alloca i8, i32 %sz, align 16
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  br i1 %cond, label %call.blk, label %skip.blk

call.blk:
  call void @many_args(i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, i32 7, i32 8, i32 9, i32 10, i32 11, i32 12) [ "funclet"(token %cp) ]
  br label %skip.blk

skip.blk:
  catchret from %cp to label %done

done:
  ret void
}

; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?test_seh_alloca_call@4HA":
; CHECK:       .seh_proc
; CHECK:       sub sp, sp, #32
; CHECK-NEXT:  .seh_stackalloc 32
; CHECK:       .seh_endprologue
; CHECK-NOT:   sub sp, sp
; CHECK-NOT:   add sp, sp
; CHECK:       bl many_args
; CHECK-NOT:   sub sp, sp
; CHECK-NOT:   add sp, sp
; CHECK:       .seh_startepilogue
; CHECK:       add sp, sp, #32
; CHECK-NEXT:  .seh_stackalloc 32
; CHECK:       .seh_endepilogue
; CHECK-NEXT:  ret

define void @test_seh_alloca_call(i32 %n) personality ptr @__C_specific_handler {
entry:
  %sz = add i32 %n, 16
  %buf = alloca i8, i32 %sz, align 16
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  call void @many_args(i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, i32 7, i32 8, i32 9, i32 10, i32 11, i32 12) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}
