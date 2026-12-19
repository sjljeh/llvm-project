; RUN: opt -S -passes=indvars < %s | FileCheck %s

declare void @may_throw(i32)
declare void @use_i32(i32) nounwind
declare i32 @pure_fn(i32) nounwind willreturn memory(none)
declare i32 @__CxxFrameHandler3(...)

; IndVarSimplify::sinkUnusedInvariants must not sink a call from a loop
; preheader into a cleanuppad exit block without a "funclet" operand bundle.
define void @no_sink_call_into_cleanuppad(i32 %a, i32 %n) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define void @no_sink_call_into_cleanuppad(
; CHECK-LABEL: entry:
; CHECK:         %v = call i32 @pure_fn(i32 %a)
; CHECK-LABEL: cleanup:
; CHECK-NEXT:    %cp = cleanuppad within none []
; CHECK-NEXT:    call void @use_i32(i32 %v) [ "funclet"(token %cp) ]
entry:
  %v = call i32 @pure_fn(i32 %a)
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  invoke void @may_throw(i32 %i)
          to label %latch unwind label %cleanup

latch:
  %inc = add i32 %i, 1
  br label %loop

cleanup:
  %cp = cleanuppad within none []
  call void @use_i32(i32 %v) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
