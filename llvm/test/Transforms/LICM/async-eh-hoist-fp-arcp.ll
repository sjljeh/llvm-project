; RUN: opt -passes='lower-trapping-eh,function(loop-mssa(licm))' -S < %s | FileCheck %s

; Under asynchronous EH, LICM::hoistRegion must NOT hoist
; trapping FP ops (e.g. `fdiv arcp` reciprocal synthesis into loop preheader)
; out of a potentially 0-trip loop or above observable stores.

define void @test_licm_hoist_arcp_fdiv(ptr %arr, i32 %n, double %d) "async-exceptions" {
entry:
  %cmp0 = icmp sgt i32 %n, 0
  br i1 %cmp0, label %loop.ph, label %exit

loop.ph:
  br label %loop

loop:
  %i = phi i32 [ 0, %loop.ph ], [ %next, %loop ]
  %gep = getelementptr double, ptr %arr, i32 %i
  %v = load double, ptr %gep, align 8
  %q = fdiv arcp double %v, %d
  store double %q, ptr %gep, align 8
  %next = add i32 %i, 1
  %cond = icmp slt i32 %next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; CHECK-LABEL: define void @test_licm_hoist_arcp_fdiv(
; CHECK: loop.ph:
; CHECK-NOT: fdiv
; CHECK: loop:
; CHECK: call double @llvm.experimental.constrained.fdiv.f64(double %v, double %d, metadata !"round.dynamic", metadata !"fpexcept.strict")
