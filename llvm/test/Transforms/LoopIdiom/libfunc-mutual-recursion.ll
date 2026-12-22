; RUN: opt -passes='loop(loop-idiom)' < %s -S | FileCheck %s

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

; Verify LoopIdiomRecognize does not synthesize calls to wcslen/strlen/memset/
; memcpy/memmove inside helpers reachable from definitions of those functions
; in the same module (preventing mutual infinite recursion such as UCRT's
; wcslen -> common_strnlen_simd -> wcslen), while still allowing synthesis in
; unrelated functions.

define i64 @wcslen(ptr %s) {
entry:
  %r = call i64 @wcslen_helper(ptr %s)
  %r2 = call i64 @wcslen_mid(ptr %s)
  %sum = add i64 %r, %r2
  ret i64 %sum
}

; CHECK-LABEL: define internal i64 @wcslen_helper(
; CHECK-NOT: call {{.*}}@wcslen(
define internal i64 @wcslen_helper(ptr %s) {
entry:
  br label %loop

loop:
  %p = phi ptr [ %s, %entry ], [ %next, %loop ]
  %c = load i16, ptr %p, align 2
  %done = icmp eq i16 %c, 0
  %next = getelementptr inbounds i8, ptr %p, i64 2
  br i1 %done, label %exit, label %loop

exit:
  %end = ptrtoint ptr %p to i64
  %start = ptrtoint ptr %s to i64
  %diff = sub i64 %end, %start
  %len = ashr exact i64 %diff, 1
  ret i64 %len
}

; CHECK-LABEL: define internal i64 @wcslen_mid(
define internal i64 @wcslen_mid(ptr %s) {
entry:
  %r = call i64 @wcslen_leaf(ptr %s)
  ret i64 %r
}

; CHECK-LABEL: define internal i64 @wcslen_leaf(
; CHECK-NOT: call {{.*}}@wcslen(
define internal i64 @wcslen_leaf(ptr %s) {
entry:
  br label %loop

loop:
  %p = phi ptr [ %s, %entry ], [ %next, %loop ]
  %c = load i16, ptr %p, align 2
  %done = icmp eq i16 %c, 0
  %next = getelementptr inbounds i8, ptr %p, i64 2
  br i1 %done, label %exit, label %loop

exit:
  %end = ptrtoint ptr %p to i64
  %start = ptrtoint ptr %s to i64
  %diff = sub i64 %end, %start
  %len = ashr exact i64 %diff, 1
  ret i64 %len
}

; Unrelated function not reachable from @wcslen may still synthesize @wcslen.
; CHECK-LABEL: define i64 @wcslen_unrelated(
; CHECK: call i64 @wcslen(
define i64 @wcslen_unrelated(ptr %s) {
entry:
  br label %loop

loop:
  %p = phi ptr [ %s, %entry ], [ %next, %loop ]
  %c = load i16, ptr %p, align 2
  %done = icmp eq i16 %c, 0
  %next = getelementptr inbounds i8, ptr %p, i64 2
  br i1 %done, label %exit, label %loop

exit:
  %end = ptrtoint ptr %p to i64
  %start = ptrtoint ptr %s to i64
  %diff = sub i64 %end, %start
  %len = ashr exact i64 %diff, 1
  ret i64 %len
}

@strlen_dispatch = global ptr @strlen_indirect_helper

define i64 @strlen(ptr %s) {
entry:
  %fn = load ptr, ptr @strlen_dispatch, align 8
  %r = call i64 %fn(ptr %s)
  ret i64 %r
}

; CHECK-LABEL: define internal i64 @strlen_indirect_helper(
; CHECK-NOT: call {{.*}}@strlen(
define internal i64 @strlen_indirect_helper(ptr %s) {
entry:
  br label %loop

loop:
  %p = phi ptr [ %s, %entry ], [ %next, %loop ]
  %c = load i8, ptr %p, align 1
  %done = icmp eq i8 %c, 0
  %next = getelementptr inbounds i8, ptr %p, i64 1
  br i1 %done, label %exit, label %loop

exit:
  %end = ptrtoint ptr %p to i64
  %start = ptrtoint ptr %s to i64
  %diff = sub i64 %end, %start
  ret i64 %diff
}

define ptr @memset(ptr %dst, i32 %val, i64 %n) {
entry:
  call void @memset_helper(ptr %dst, i32 %val, i64 %n)
  ret ptr %dst
}

; CHECK-LABEL: define internal void @memset_helper(
; CHECK-NOT: llvm.memset
define internal void @memset_helper(ptr %dst, i32 %val, i64 %n) {
entry:
  %cmp = icmp eq i64 %n, 0
  br i1 %cmp, label %exit, label %loop.preheader

loop.preheader:
  %byte = trunc i32 %val to i8
  br label %loop

loop:
  %i = phi i64 [ 0, %loop.preheader ], [ %inc, %loop ]
  %p = getelementptr i8, ptr %dst, i64 %i
  store i8 %byte, ptr %p, align 1
  %inc = add i64 %i, 1
  %done = icmp eq i64 %inc, %n
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

define ptr @memcpy(ptr %dst, ptr %src, i64 %n) {
entry:
  call void @memcpy_helper(ptr %dst, ptr %src, i64 %n)
  ret ptr %dst
}

; CHECK-LABEL: define internal void @memcpy_helper(
; CHECK-NOT: llvm.memcpy
; CHECK-NOT: llvm.memmove
define internal void @memcpy_helper(ptr noalias %dst, ptr noalias %src, i64 %n) {
entry:
  %cmp = icmp eq i64 %n, 0
  br i1 %cmp, label %exit, label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %ps = getelementptr i8, ptr %src, i64 %i
  %v = load i8, ptr %ps, align 1
  %pd = getelementptr i8, ptr %dst, i64 %i
  store i8 %v, ptr %pd, align 1
  %inc = add i64 %i, 1
  %done = icmp eq i64 %inc, %n
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

define ptr @memmove(ptr %dst, ptr %src, i64 %n) {
entry:
  call void @memmove_helper(ptr %dst, ptr %src, i64 %n)
  ret ptr %dst
}

; CHECK-LABEL: define internal void @memmove_helper(
; CHECK-NOT: llvm.memmove
define internal void @memmove_helper(ptr %dst, ptr %src, i64 %n) {
entry:
  %cmp = icmp eq i64 %n, 0
  br i1 %cmp, label %exit, label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %ps = getelementptr i8, ptr %src, i64 %i
  %v = load i8, ptr %ps, align 1
  %pd = getelementptr i8, ptr %dst, i64 %i
  store i8 %v, ptr %pd, align 1
  %inc = add i64 %i, 1
  %done = icmp eq i64 %inc, %n
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"wchar_size", i32 2}
