; RUN: opt -S -passes=jump-threading < %s | FileCheck %s

; Ensure JumpThreading does not crash when duplicating a conditional branch
; on a PHI incoming from a catchret block.

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @foo()
declare void @bar()

; CHECK-LABEL: define void @test_jt_xor_catchret(
; CHECK-LABEL: catch:
; CHECK:       %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NEXT:  catchret from %cp to label %[[SPLIT:.*]]
; CHECK:       [[SPLIT]]:
; CHECK:       br i1 %flag, label %if.then, label %if.else

define void @test_jt_xor_catchret(i1 %flag) personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @may_throw()
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %try.cont

try.cont:
  %caught = phi i1 [ true, %entry ], [ false, %catch ]
  %cond = xor i1 %caught, %flag
  br i1 %cond, label %if.then, label %if.else

if.then:
  call void @foo()
  ret void

if.else:
  call void @bar()
  ret void
}
