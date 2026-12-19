; RUN: opt -S -passes=jump-threading < %s | FileCheck %s

declare void @may_throw()
declare i32 @__CxxFrameHandler3(...)

; JumpThreading::simplifyPartiallyRedundantLoad must not hoist a load across
; catchret into a catchpad block.
define i32 @no_pre_load_into_catchpad(ptr %p) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @no_pre_load_into_catchpad(
; CHECK-LABEL: catch:
; CHECK-NEXT:    %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NEXT:    catchret from %cp to label %cont
; CHECK-LABEL: cont:
; CHECK:         %v = load i32, ptr %p, align 4
entry:
  invoke void @may_throw()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  store i32 1, ptr %p, align 4
  br label %cont

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %cont

cont:
  %v = load i32, ptr %p, align 4
  %cmp = icmp eq i32 %v, 1
  br i1 %cmp, label %t, label %f

t:
  ret i32 10

f:
  ret i32 20
}
