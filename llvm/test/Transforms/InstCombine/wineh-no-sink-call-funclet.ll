; RUN: opt -S -passes=instcombine < %s | FileCheck %s

declare void @may_throw()
declare void @use_i32(i32) nounwind
declare i32 @pure_fn(i32) nounwind willreturn memory(none)
declare i32 @__CxxFrameHandler3(...)

; InstCombine must not sink a call into a cleanuppad (or a block dominated by a
; cleanuppad), because sinking drops the required "funclet" operand bundle.
define void @no_sink_call_into_cleanuppad(i32 %a, i1 %cond) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define void @no_sink_call_into_cleanuppad(
; CHECK-LABEL: entry:
; CHECK:         %v = call i32 @pure_fn(i32 %a)
; CHECK-NEXT:    invoke void @may_throw()
; CHECK-LABEL: cleanup.body:
; CHECK-NOT:     call i32 @pure_fn
; CHECK:         call void @use_i32(i32 %v) [ "funclet"(token %cp) ]
entry:
  %v = call i32 @pure_fn(i32 %a)
  invoke void @may_throw()
          to label %normal unwind label %cleanup

normal:
  ret void

cleanup:
  %cp = cleanuppad within none []
  br i1 %cond, label %cleanup.body, label %cleanup.done

cleanup.body:
  call void @use_i32(i32 %v) [ "funclet"(token %cp) ]
  br label %cleanup.done

cleanup.done:
  cleanupret from %cp unwind to caller
}
