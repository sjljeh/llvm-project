; RUN: opt -passes=inline -S < %s | FileCheck %s
; RUN: opt -passes=always-inline -S < %s | FileCheck %s

; Do not inline callees containing dynamic allocas into WinEH catchpad or
; cleanuppad funclets (even when marked alwaysinline), because dynamic stack
; probing / SP adjustment inside a WinEH funclet corrupts its frame / shadow
; space / unwind info. Static allocas and x86-32 inalloca calls remain
; eligible, and dynamic allocas can still be inlined into the parent function.

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use_ptr(ptr)

define internal void @dyn_alloca_helper(i32 %n) alwaysinline {
entry:
  %p = alloca i32, i32 %n, align 16
  call void @use_ptr(ptr %p)
  ret void
}

define internal void @static_alloca_helper() alwaysinline {
entry:
  %p = alloca i32, align 4
  call void @use_ptr(ptr %p)
  ret void
}

define void @test_catchpad(i32 %n) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define void @test_catchpad(
; CHECK:       catch:
; CHECK-NOT:   alloca i32, i32
; CHECK:       call void @dyn_alloca_helper(i32 %n) [ "funclet"(token %cp) ]
; CHECK-NOT:   call void @static_alloca_helper
entry:
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @dyn_alloca_helper(i32 %n) [ "funclet"(token %cp) ]
  call void @static_alloca_helper() [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

exit:
  ret void
}

define void @test_cleanuppad(i32 %n) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define void @test_cleanuppad(
; CHECK:       cleanup:
; CHECK-NOT:   alloca i32, i32
; CHECK:       call void @dyn_alloca_helper(i32 %n) [ "funclet"(token %cl) ]
entry:
  invoke void @may_throw()
          to label %exit unwind label %cleanup

cleanup:
  %cl = cleanuppad within none []
  call void @dyn_alloca_helper(i32 %n) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

exit:
  ret void
}

define void @test_parent_allowed(i32 %n) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define void @test_parent_allowed(
; CHECK-NOT:   call void @dyn_alloca_helper
; CHECK:       alloca i32, i32 %n
entry:
  call void @dyn_alloca_helper(i32 %n)
  invoke void @may_throw()
          to label %exit unwind label %cleanup

cleanup:
  %cl = cleanuppad within none []
  cleanupret from %cl unwind to caller

exit:
  ret void
}
