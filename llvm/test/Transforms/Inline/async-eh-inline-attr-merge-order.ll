; RUN: opt -passes=inline -S < %s | FileCheck %s

; InlineFunctionImpl must merge `"async-exceptions"` into the
; caller BEFORE cloning and running HandleCallsInBlockInlinedThroughInvoke, so
; a `nounwind` call in an async-EH callee inlined into a non-/EHa caller's
; `invoke` is properly converted to an `invoke` instead of remaining a `call`.

declare i32 @__CxxFrameHandler3(...)
declare void @extern_c_fault() nounwind

define internal void @async_callee() "async-exceptions" {
entry:
  call void @extern_c_fault()
  ret void
}

define void @caller() personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @async_callee()
          to label %exit unwind label %cs

cs:
  %c = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %c [ptr null, i32 64, ptr null]
  catchret from %cp to label %exit

exit:
  ret void
}

; CHECK-LABEL: define void @caller()
; CHECK: invoke void @extern_c_fault()
; CHECK-NEXT: to label %{{.*}} unwind label %cs
