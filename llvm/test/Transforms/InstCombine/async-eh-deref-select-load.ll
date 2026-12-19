; RUN: opt -passes=instcombine -S < %s | FileCheck %s

; Under asynchronous EH, Loads.cpp::isSafeToLoadUnconditionally
; must NOT trust `dereferenceable` on non-alloca pointers; InstCombine must not
; speculate `load (select c, p1, p2)` into unconditional loads of both arms.

define i32 @test_deref_select_load(i1 %c, ptr dereferenceable(4) align 4 %p1, ptr dereferenceable(4) align 4 %p2) "async-exceptions" {
entry:
  %sel = select i1 %c, ptr %p1, ptr %p2
  %v = load i32, ptr %sel, align 4
  ret i32 %v
}

; CHECK-LABEL: define i32 @test_deref_select_load(
; CHECK: %sel = select i1 %c, ptr %p1, ptr %p2
; CHECK: %v = load i32, ptr %sel, align 4
; CHECK: ret i32 %v
