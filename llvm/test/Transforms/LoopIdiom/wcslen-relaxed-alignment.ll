; RUN: opt -passes='loop(loop-idiom)' < %s -S | FileCheck %s

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

; Under relaxed-alignment, load i16 align 2 does not prove the base pointer is
; 2-byte aligned at runtime, so LoopIdiomRecognize must not synthesize wcslen
; unless SCEV proves alignment.

; CHECK-LABEL: define i64 @relaxed_unproven_ptr(
; CHECK-NOT: call {{.*}}@wcslen
define i64 @relaxed_unproven_ptr(ptr %p) #0 {
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %inc = add i64 %i, 1
  %p_i = getelementptr i16, ptr %p, i64 %i
  %ch = load i16, ptr %p_i, align 2
  %cmp = icmp eq i16 %ch, 0
  br i1 %cmp, label %exit, label %loop

exit:
  ret i64 %i
}

; Explicitly masked 2-byte aligned pointer may still synthesize wcslen under
; relaxed-alignment.
; CHECK-LABEL: define i64 @relaxed_masked_ptr(
; CHECK: call i64 @wcslen(
define i64 @relaxed_masked_ptr(ptr %p) #0 {
entry:
  %aligned = call ptr @llvm.ptrmask.p0.i64(ptr %p, i64 -2)
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %inc = add i64 %i, 1
  %p_i = getelementptr i16, ptr %aligned, i64 %i
  %ch = load i16, ptr %p_i, align 2
  %cmp = icmp eq i16 %ch, 0
  br i1 %cmp, label %exit, label %loop

exit:
  ret i64 %i
}

declare ptr @llvm.ptrmask.p0.i64(ptr, i64)

attributes #0 = { "relaxed-alignment" }

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"wchar_size", i32 2}
