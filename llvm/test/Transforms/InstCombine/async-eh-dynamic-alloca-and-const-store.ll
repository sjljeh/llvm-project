; RUN: opt -passes='lower-trapping-eh,instcombine' -S < %s | FileCheck %s
; RUN: opt -passes='lower-trapping-eh,sroa' -S < %s | FileCheck %s --check-prefix=SROA

; Under asynchronous EH:
; (1) InstCombine::visitAllocSite must NOT delete a dynamic alloca (which
;     lowers to __chkstk and may raise STATUS_STACK_OVERFLOW).
; (2) InstCombineLoadStoreAlloca::visitStoreInst must NOT delete a throwing
;     store to a constant global (which raises STATUS_ACCESS_VIOLATION).

@ro = constant i32 42, align 4

define i32 @test_dyn_alloca(i64 %n) "async-exceptions" {
entry:
  %a = alloca i8, i64 %n
  ret i32 0
}

define i32 @test_store_to_const_global() "async-exceptions" {
entry:
  store i32 99, ptr @ro, align 4
  ret i32 1
}

; CHECK-LABEL: define i32 @test_dyn_alloca(
; CHECK: alloca i8, i64 %n
; CHECK: ret i32 0

; CHECK-LABEL: define i32 @test_store_to_const_global(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 99, ptr align 4 @ro)
; CHECK: ret i32 1

define i32 @test_sroa_dyn_alloca(i64 %n) "async-exceptions" {
entry:
  %p = alloca ptr, align 8
  %a = alloca i8, i64 %n
  store ptr %a, ptr %p, align 8
  ret i32 0
}

; SROA-LABEL: define i32 @test_sroa_dyn_alloca(
; SROA: alloca i8, i64 %n
; SROA: ret i32 0
