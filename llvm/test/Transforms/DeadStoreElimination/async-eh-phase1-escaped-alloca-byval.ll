; RUN: opt -passes='lower-trapping-eh,dse' -S < %s | FileCheck %s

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
; CHECK: call void @llvm.trapping.store.p0.p0(ptr %a, ptr align 8 @g)
; CHECK: store volatile i32 42, ptr %a
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %bad)

; CHECK-LABEL: define void @escaped_byval_before_fault(
; CHECK: call void @llvm.trapping.store.p0.p0(ptr %a, ptr align 8 @g)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 42, ptr align 4 %a)
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %bad)
