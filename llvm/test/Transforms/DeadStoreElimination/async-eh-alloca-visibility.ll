; RUN: opt -S -passes='lower-trapping-eh,dse' < %s | FileCheck %s

declare i32 @__CxxFrameHandler3(...)
declare void @may_fault(ptr)
declare void @escape(ptr)

; Under asynchronous EH (/EHa):
; - %obs is modified and loaded in the catch handler -> the first store must be
;   preserved across the potentially faulting store to %p.
; - %esc is escaped and modified -> the first store must be preserved while an
;   in-function handler exists.
; - %local is never used in any EH-reachable block -> the overwritten first
;   store is dead and eliminated even across a potentially faulting store.
define i32 @dse_async_eh_alloca_visibility(ptr %p) "async-exceptions" personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @dse_async_eh_alloca_visibility(
; CHECK-LABEL: entry:
; CHECK:         store volatile i32 1, ptr %obs
; CHECK:         store volatile i32 10, ptr %esc
; CHECK-NOT:     store i32 100, ptr %local
; CHECK:         call void @escape(ptr %esc)
; CHECK:         call void @llvm.trapping.store.i32.p0(i32 0, ptr align 4 %p)
; CHECK:         store volatile i32 2, ptr %obs
; CHECK:         store volatile i32 20, ptr %esc
; CHECK:         store i32 200, ptr %local
; CHECK:         invoke void @may_fault(ptr %p)
entry:
  %obs = alloca i32, align 4
  %esc = alloca i32, align 4
  %local = alloca i32, align 4
  store i32 1, ptr %obs, align 4
  store i32 10, ptr %esc, align 4
  store i32 100, ptr %local, align 4
  call void @escape(ptr %esc)
  store i32 0, ptr %p, align 4
  store i32 2, ptr %obs, align 4
  store i32 20, ptr %esc, align 4
  store i32 200, ptr %local, align 4
  invoke void @may_fault(ptr %p)
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %v = load i32, ptr %obs, align 4
  catchret from %cp to label %ret.caught

ret.caught:
  ret i32 %v

exit:
  %lv = load i32, ptr %local, align 4
  ret i32 %lv
}
