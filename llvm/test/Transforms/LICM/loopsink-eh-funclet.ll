; RUN: opt -S -passes=loop-sink < %s | FileCheck %s

; Ensure LoopSink does not sink a CallBase from a loop preheader into a
; catchpad funclet without a matching funclet operand bundle.

target triple = "x86_64-pc-windows-msvc"

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare i32 @pure_fn(i32) nounwind willreturn memory(none)
declare void @use(i32)

; CHECK-LABEL: define void @test_loopsink_into_catch(
; CHECK-LABEL: entry:
; CHECK-NEXT:  %v = call i32 @pure_fn(i32 %x)
; CHECK-NEXT:  br label %loop
; CHECK-LABEL: catch:
; CHECK-NEXT:  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NEXT:  call void @use(i32 %v) [ "funclet"(token %cp) ]
; CHECK-NEXT:  catchret from %cp to label %latch

define void @test_loopsink_into_catch(i32 %x, i32 %n) personality ptr @__CxxFrameHandler3 !prof !0 {
entry:
  %v = call i32 @pure_fn(i32 %x)
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  invoke void @may_throw()
          to label %latch unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @use(i32 %v) [ "funclet"(token %cp) ]
  catchret from %cp to label %latch

latch:
  %inc = add i32 %i, 1
  %cmp = icmp slt i32 %inc, %n
  br i1 %cmp, label %loop, label %exit, !prof !1

exit:
  ret void
}

!0 = !{!"function_entry_count", i64 100}
!1 = !{!"branch_weights", i32 100, i32 1}
