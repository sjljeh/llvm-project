; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s

declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @touch_mem(ptr) nounwind
declare void @may_throw()
declare i32 @_except_handler3(...)
declare i32 @_except_handler4(...)

define internal i32 @filter() {
  ret i32 1
}

; Under _except_handler4, base TryLevel is -2 (never -1). Nounwind memory calls
; preserve the enclosing __try state (0) inside __try and restore -2 outside.
define void @eh4_nounwind_call_in_try(ptr %p) personality ptr @_except_handler4 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  call void @touch_mem(ptr %p)
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

done:
  call void @touch_mem(ptr %p)
  ret void

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @filter]
  catchret from %cp to label %recover

recover:
  ret void
}

; CHECK-LABEL: _eh4_nounwind_call_in_try:
; CHECK:       movl $-2, [[STATE:-[0-9]+]](%ebp)
; CHECK:       movl $0, [[STATE]](%ebp)
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK-NOT:   movl $-2, [[STATE]](%ebp)
; CHECK:       calll _touch_mem
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       movl $-2, [[STATE]](%ebp)
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       calll _touch_mem
; CHECK:       retl

; A throwing call (not invoke, not nounwind) inside __try must execute in the
; base state (-2 for _except_handler4) rather than inheriting the __try state.
define void @eh4_throwing_call_in_try(ptr %p) personality ptr @_except_handler4 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  call void @touch_mem(ptr %p)
  call void @may_throw()
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

done:
  ret void

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @filter]
  catchret from %cp to label %recover

recover:
  ret void
}

; CHECK-LABEL: _eh4_throwing_call_in_try:
; CHECK:       movl $-2, [[STATE:-[0-9]+]](%ebp)
; CHECK:       movl $0, [[STATE]](%ebp)
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK-NOT:   movl $-2, [[STATE]](%ebp)
; CHECK:       calll _touch_mem
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       movl $-2, [[STATE]](%ebp)
; CHECK:       calll _may_throw
; CHECK:       retl

; Same check for _except_handler3: nounwind call preserves state 0, throwing
; call transitions back to base state -1.
define void @eh3_throwing_vs_nounwind(ptr %p) personality ptr @_except_handler3 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  call void @touch_mem(ptr %p)
  call void @may_throw()
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

done:
  ret void

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @filter]
  catchret from %cp to label %recover

recover:
  ret void
}

; CHECK-LABEL: _eh3_throwing_vs_nounwind:
; CHECK:       movl $-1, [[STATE:-[0-9]+]](%ebp)
; CHECK:       movl $0, [[STATE]](%ebp)
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       calll _touch_mem
; CHECK:       movl $-1, [[STATE]](%ebp)
; CHECK:       calll _may_throw
; CHECK:       retl
