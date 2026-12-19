; RUN: opt -passes='lower-trapping-eh,instcombine' -S < %s | FileCheck %s

; Under asynchronous EH, isRemovableWrite and
; isAllocSiteRemovable must check mayThrow() so faulting memcpy/memset/stores
; to local allocas or malloc results (which may return null) are never deleted.

declare ptr @malloc(i64)
declare void @free(ptr)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly, ptr noalias readonly, i64, i1 immarg)
declare void @llvm.memset.p0.i64(ptr writeonly, i8, i64, i1 immarg)

define void @memcpy_from_param_to_alloca(ptr %src) "async-exceptions" {
entry:
  %buf = alloca [64 x i8], align 16
  call void @llvm.memcpy.p0.p0.i64(ptr %buf, ptr %src, i64 64, i1 false)
  ret void
}

define void @malloc_store_free(i64 %n) "async-exceptions" {
entry:
  %p = call ptr @malloc(i64 %n)
  store i32 42, ptr %p, align 4
  call void @free(ptr %p)
  ret void
}

define void @malloc_memset_free(i64 %n) "async-exceptions" {
entry:
  %p = call ptr @malloc(i64 %n)
  call void @llvm.memset.p0.i64(ptr %p, i8 1, i64 64, i1 false)
  call void @free(ptr %p)
  ret void
}

; CHECK-LABEL: define void @memcpy_from_param_to_alloca(
; CHECK: call void @llvm.trapping.memcpy.p0.p0.i64(
; CHECK: ret void

; CHECK-LABEL: define void @malloc_store_free(
; CHECK: call ptr @malloc(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 42, ptr align 4
; CHECK: call void @free(
; CHECK: ret void

; CHECK-LABEL: define void @malloc_memset_free(
; CHECK: call ptr @malloc(
; CHECK: call void @llvm.trapping.memset.p0.i64(
; CHECK: call void @free(
; CHECK: ret void
