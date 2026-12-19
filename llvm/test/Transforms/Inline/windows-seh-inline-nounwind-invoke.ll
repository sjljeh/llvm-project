; RUN: opt -passes=inline -S %s | FileCheck %s

target triple = "x86_64-pc-windows-msvc"

declare void @RaiseException(i32, i32, i32, ptr) nounwind
declare i32 @__C_specific_handler(...)
declare void @dtor(ptr) nounwind

define internal void @fin_helper() nounwind {
  call void @RaiseException(i32 1, i32 0, i32 0, ptr null)
  ret void
}

; When inlining a nounwind helper into an invoke inside a function with an
; asynchronous EH personality (__C_specific_handler), non-intrinsic calls that
; may raise SEH exceptions (e.g., extern "C" RaiseException) must still be
; rewritten to invokes targeting the caller's unwind edge.
define void @caller_seh(ptr %p) personality ptr @__C_specific_handler {
; CHECK-LABEL: define void @caller_seh(
; CHECK:       invoke void @RaiseException(i32 1, i32 0, i32 0, ptr null)
; CHECK-NEXT:          to label %{{.*}} unwind label %ehcleanup
; CHECK:       ehcleanup:
; CHECK:       %[[PAD:.*]] = cleanuppad within none []
; CHECK:       call void @dtor(ptr %p) [ "funclet"(token %[[PAD]]) ]
; CHECK:       cleanupret from %[[PAD]] unwind to caller
entry:
  invoke void @fin_helper()
          to label %cont unwind label %ehcleanup

cont:
  ret void

ehcleanup:
  %pad = cleanuppad within none []
  call void @dtor(ptr %p) [ "funclet"(token %pad) ]
  cleanupret from %pad unwind to caller
}
