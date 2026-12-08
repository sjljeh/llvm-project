; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()
declare void @dtor(ptr) nounwind
declare void @dtor_byval(ptr byval([64 x i8])) nounwind
declare void @use(ptr)

; CRITICAL-01: Nested try where the inner catch owns a destructor state.
; Localizing the outer TryHigh must not assert or mis-index FI.LocalState.
; CHECK-LABEL: nested_try_inner_catch_dtor:
; CHECK:       $cppxdata$nested_try_inner_catch_dtor:
; CHECK:       $tryMap$nested_try_inner_catch_dtor:
; CHECK:       $ip2state$nested_try_inner_catch_dtor:
define void @nested_try_inner_catch_dtor() uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %obj = alloca i32, align 4
  invoke void @may_throw()
          to label %done unwind label %inner.dispatch

inner.dispatch:
  %inner.cs = catchswitch within none [label %inner.catch] unwind label %outer.dispatch

inner.catch:
  %inner.cp = catchpad within %inner.cs [ptr null, i32 64, ptr null]
  invoke void @may_throw() [ "funclet"(token %inner.cp) ]
          to label %inner.ret unwind label %inner.cleanup

inner.cleanup:
  %inner.clean = cleanuppad within %inner.cp []
  call void @dtor(ptr %obj) [ "funclet"(token %inner.clean) ]
  cleanupret from %inner.clean unwind label %outer.dispatch

inner.ret:
  catchret from %inner.cp to label %done

outer.dispatch:
  %outer.cs = catchswitch within none [label %outer.catch] unwind to caller

outer.catch:
  %outer.cp = catchpad within %outer.cs [ptr null, i32 64, ptr null]
  catchret from %outer.cp to label %done

done:
  ret void
}

; CRITICAL-02: Stack realignment (align 32 local) must fall back from direct
; FH4 destructor actions to an outlined cleanup funclet.
; CHECK-LABEL: realigned_direct_dtor_fallback:
; CHECK:       "?dtor${{[0-9]+}}@?0?realigned_direct_dtor_fallback@4HA":
; CHECK:       callq dtor
define void @realigned_direct_dtor_fallback() uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %big = alloca [32 x i8], align 32
  %obj = alloca i32, align 4
  call void @use(ptr %big)
  call void @use(ptr %obj)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; CRITICAL-02: Overaligned static alloca under no-realign-stack must not leave
; UME.Object.FrameIndex uninitialized; it must fall back cleanly to Cleanup.
; CHECK-LABEL: norealign_overaligned_dtor:
; CHECK:       "?dtor${{[0-9]+}}@?0?norealign_overaligned_dtor@4HA":
; CHECK:       callq dtor
define void @norealign_overaligned_dtor() uwtable "no-realign-stack" personality ptr @__CxxFrameHandler4 {
entry:
  %obj = alloca [32 x i8], align 32
  call void @use(ptr %obj)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; CRITICAL-05: A cleanup call with ABI-changing byval must not be lowered as a
; direct FH4 destructor action.
; CHECK-LABEL: byval_cleanup_not_direct:
; CHECK:       "?dtor${{[0-9]+}}@?0?byval_cleanup_not_direct@4HA":
; CHECK:       callq dtor_byval
define void @byval_cleanup_not_direct() uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %obj = alloca [64 x i8], align 8
  call void @use(ptr %obj)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  call void @dtor_byval(ptr byval([64 x i8]) %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; HIGH-07: FH4 noexcept must emit __CxxFrameHandler4 even without uwtable.
; CHECK-LABEL: noexcept_without_uwtable:
; CHECK:       .seh_handler __CxxFrameHandler4, @unwind, @except
; CHECK:       $cppxdata$noexcept_without_uwtable:
; CHECK-NEXT:  .byte 96
define void @noexcept_without_uwtable() nounwind "msvc-cxx-eh4-noexcept" personality ptr @__CxxFrameHandler4 {
entry:
  call void @may_throw()
  ret void
}
