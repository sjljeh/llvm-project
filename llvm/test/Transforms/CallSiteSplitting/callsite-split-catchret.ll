; RUN: opt -S -passes=callsite-splitting < %s | FileCheck %s

; Ensure CallSiteSplitting splits the edge out of catchret *after* the catchret
; instruction so the cloned call is placed outside the catchpad funclet.

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw(i32)
declare void @ext(i32)

define internal void @callee(i32 %v) {
  call void @ext(i32 %v)
  ret void
}

; CHECK-LABEL: define i32 @test_callsite_split_catchret(
; CHECK-LABEL: catch:
; CHECK:       %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NOT:   call void @callee
; CHECK-NEXT:  catchret from %cp to label %[[SPLIT:.*]]
; CHECK:       [[SPLIT]]:
; CHECK-NEXT:  call void @callee(i32 1)
; CHECK-NEXT:  br label %try.cont

define i32 @test_callsite_split_catchret(i32 %x) personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @may_throw(i32 %x)
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %try.cont

try.cont:
  %caught = phi i32 [ 0, %entry ], [ 1, %catch ]
  call void @callee(i32 %caught)
  ret i32 %caught
}
