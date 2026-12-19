; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s

; Under asynchronous EH, DAGCombiner::visitLOAD must NOT:
; (1) delete a load whose use simplifies away during SDAG combining
; (2) narrow `trunc (load i64, ptr %p) to i8` into a 1-byte load (which drops
;     guard-page / upper-byte access violation faults).

define i32 @test_load_consumer_folds(ptr %p) "async-exceptions" {
entry:
  %v = load i32, ptr %p, align 4
  %z = and i32 %v, 0
  ret i32 %z
}

define i8 @test_load_narrow_i64_to_i8(ptr %p) "async-exceptions" {
entry:
  %v = load i64, ptr %p, align 8
  %t = trunc i64 %v to i8
  ret i8 %t
}

; CHECK-LABEL: test_load_consumer_folds:
; CHECK: movl (%rcx),
; CHECK: retq

; CHECK-LABEL: test_load_narrow_i64_to_i8:
; CHECK: movq (%rcx), %rax
; CHECK-NOT: movzbl (%rcx),
; CHECK: retq
