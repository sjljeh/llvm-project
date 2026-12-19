; RUN: opt -passes='lower-trapping-eh,dse' -S < %s | FileCheck %s

; Under asynchronous EH, DSEState::isRemovable must check
; !SI->mayThrow() on StoreInst and !MI->mayThrow() on MemSetInst so faulting
; stores/memsets on potentially-null malloc buffers or OOB pointers are kept.

declare ptr @malloc(i64)
declare void @free(ptr)
declare void @llvm.memset.p0.i64(ptr writeonly, i8, i64, i1 immarg)

define void @dse_malloc_store_free(i64 %n) "async-exceptions" {
entry:
  %p = call ptr @malloc(i64 %n)
  store i32 42, ptr %p, align 4
  call void @free(ptr %p)
  ret void
}

define void @dse_malloc_memset_free(i64 %n) "async-exceptions" {
entry:
  %p = call ptr @malloc(i64 %n)
  call void @llvm.memset.p0.i64(ptr %p, i8 1, i64 64, i1 false)
  call void @free(ptr %p)
  ret void
}

define void @dse_oob_alloca_store(i64 %idx) "async-exceptions" {
entry:
  %buf = alloca [4 x i32], align 16
  %gep = getelementptr i32, ptr %buf, i64 %idx
  store i32 7, ptr %gep, align 4
  ret void
}

; CHECK-LABEL: define void @dse_malloc_store_free(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 42, ptr align 4 %p)
; CHECK: ret void

; CHECK-LABEL: define void @dse_malloc_memset_free(
; CHECK: call void @llvm.trapping.memset.p0.i64(ptr %p
; CHECK: ret void

; CHECK-LABEL: define void @dse_oob_alloca_store(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 7, ptr align 4 %gep)
; CHECK: ret void
