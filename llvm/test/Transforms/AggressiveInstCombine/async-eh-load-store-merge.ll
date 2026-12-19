; RUN: opt -passes='lower-trapping-eh,aggressive-instcombine' -S < %s | FileCheck %s

; Under asynchronous EH, AggressiveInstCombine's
; foldConsecutiveLoads and mergePartStores must NOT hoist or reorder faulting
; loads/stores across non-aliasing observable stores.

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

define i16 @test_fold_consecutive_loads(ptr noalias %p, ptr noalias %stage) "async-exceptions" {
entry:
  %b0 = load i8, ptr %p, align 1
  store i32 1, ptr %stage, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 1
  %b1 = load i8, ptr %p1, align 1
  %z0 = zext i8 %b0 to i16
  %z1 = zext i8 %b1 to i16
  %sh = shl nuw i16 %z1, 8
  %res = or i16 %z0, %sh
  ret i16 %res
}

define void @test_merge_part_stores(ptr noalias %p, i16 %v) "async-exceptions" {
entry:
  %local = alloca i32, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 1
  %hi = lshr i16 %v, 8
  %b1 = trunc i16 %hi to i8
  %b0 = trunc i16 %v to i8
  store i8 %b1, ptr %p1, align 1
  store i32 1, ptr %local, align 4
  store i8 %b0, ptr %p, align 1
  ret void
}

; CHECK-LABEL: define i16 @test_fold_consecutive_loads(
; CHECK: call i8 @llvm.trapping.load.i8.p0(ptr align 1 %p)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %stage)
; CHECK: call i8 @llvm.trapping.load.i8.p0(ptr align 1 %p1)

; CHECK-LABEL: define void @test_merge_part_stores(
; CHECK: call void @llvm.trapping.store.i8.p0(i8 %b1, ptr align 1 %p1)
; CHECK: store i32 1, ptr %local
; CHECK: call void @llvm.trapping.store.i8.p0(i8 %b0, ptr align 1 %p)
