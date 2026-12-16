; RUN: opt -mtriple=x86_64-pc-windows-msvc -S -passes=win-eh-prepare < %s | FileCheck %s
; RUN: llc -O0 -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ASM

; Ensure WinEHPrepare handles demoting a cross-funclet PHI value used by a
; single-predecessor PHI block reached from a catchret.

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use(i32)

; CHECK-LABEL: define void @test_wineh_single_pred_phi(
; CHECK-LABEL: catch:
; CHECK:       %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NEXT:  catchret from %cp to label %[[SPLIT:.*]]
; CHECK:       [[SPLIT]]:
; CHECK-NEXT:  %v.wineh.reload = load i32, ptr %v.wineh.spillslot
; CHECK-NEXT:  call void @use(i32 %v.wineh.reload)
; CHECK-NEXT:  br label %exit

; ASM-LABEL: test_wineh_single_pred_phi:
; ASM:       callq use

define void @test_wineh_single_pred_phi(i1 %cond) personality ptr @__CxxFrameHandler3 {
entry:
  br i1 %cond, label %t1, label %t2

t1:
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

t2:
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %v = phi i32 [ 1, %t1 ], [ 2, %t2 ]
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %after.catch

after.catch:
  %p = phi i32 [ %v, %catch ]
  call void @use(i32 %p)
  br label %exit

exit:
  ret void
}
