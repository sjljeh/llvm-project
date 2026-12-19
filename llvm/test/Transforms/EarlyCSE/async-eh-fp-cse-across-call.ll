; RUN: opt -passes='lower-trapping-eh,early-cse' -S < %s | FileCheck %s
; RUN: opt -passes='lower-trapping-eh,gvn' -S < %s | FileCheck %s

; Under asynchronous EH, EarlyCSE must NOT CSE a trapping FP
; division across an intervening call (such as `_controlfp` unmasking FP traps
; or an SEH scope boundary).

declare void @unmask_fp_traps()

define double @test_earlycse_fp_across_call(double %a, double %b) "async-exceptions" {
entry:
  %r1 = fdiv double %a, %b
  call void @unmask_fp_traps()
  %r2 = fdiv double %a, %b
  %sum = fadd double %r1, %r2
  ret double %sum
}

; CHECK-LABEL: define double @test_earlycse_fp_across_call(
; CHECK: %r1 = call double @llvm.experimental.constrained.fdiv.f64(double %a, double %b, metadata !"round.dynamic", metadata !"fpexcept.strict")
; CHECK: call void @unmask_fp_traps()
; CHECK: %r2 = call double @llvm.experimental.constrained.fdiv.f64(double %a, double %b, metadata !"round.dynamic", metadata !"fpexcept.strict")
