; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s

declare i32 @_except_handler3_noexcept(...)
declare i32 @_except_handler4_noexcept(...)
declare void @may_throw()
declare void @touch(ptr)

define dso_local i32 @seh_noexcept_eh3() "msvc-cxx-eh-noexcept" personality ptr @_except_handler3_noexcept {
entry:
  invoke void @may_throw()
          to label %ret unwind label %catch.dispatch
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %ret
ret:
  ret i32 0
}

define dso_local i32 @seh_noexcept_eh4() sspstrong "msvc-cxx-eh-noexcept" personality ptr @_except_handler4_noexcept {
entry:
  %buf = alloca [32 x i8], align 4
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %ret unwind label %catch.dispatch
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %ret
ret:
  ret i32 0
}

; CHECK-LABEL: _seh_noexcept_eh3:
; CHECK:       movl $__except_handler3_noexcept,
; CHECK-LABEL: _seh_noexcept_eh4:
; CHECK:       movl $__except_handler4_noexcept,
; CHECK:       L__ehtable$seh_noexcept_eh4:
; CHECK-NEXT:  .long -2 # GSCookieOffset
; CHECK-NEXT:  .long 0 # GSCookieXOROffset
; CHECK-NEXT:  .long -40 # EHCookieOffset
; CHECK-NEXT:  .long 0 # EHCookieXOROffset
; CHECK-NEXT:  .long -2 # ToState
; CHECK:       .safeseh __except_handler3_noexcept
; CHECK:       .safeseh __except_handler4_noexcept
