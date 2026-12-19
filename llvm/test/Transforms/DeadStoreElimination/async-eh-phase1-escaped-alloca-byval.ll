; RUN: opt -passes=dse -S < %s | FileCheck %s

; Under asynchronous EH, even in a callee without a personality
; function, a hardware fault can invoke a caller's SEH Phase-1 filter BEFORE
; unwinding the callee's stack frame. DSE::eliminateDeadWritesAtEndOfFunction
; and AliasAnalysis::isNotVisibleOnUnwind (for byval args) must NOT delete
; stores to escaped allocas or escaped byval arguments preceding a faulting op.

@g = external global ptr

define void @escaped_alloca_before_fault(ptr %bad) "async-exceptions" {
entry:
  %a = alloca i32, align 4
  store ptr %a, ptr @g, align 8
  store i32 42, ptr %a, align 4
  %v = load i32, ptr %bad, align 4
  ret void
}

define void @escaped_byval_before_fault(ptr byval(i32) %a, ptr %bad) "async-exceptions" {
entry:
  store ptr %a, ptr @g, align 8
  store i32 42, ptr %a, align 4
  %v = load i32, ptr %bad, align 4
  ret void
}

; CHECK-LABEL: define void @escaped_alloca_before_fault(
; CHECK: store ptr %a, ptr @g
; CHECK: store i32 42, ptr %a
; CHECK: load i32, ptr %bad

; CHECK-LABEL: define void @escaped_byval_before_fault(
; CHECK: store ptr %a, ptr @g
; CHECK: store i32 42, ptr %a
; CHECK: load i32, ptr %bad
