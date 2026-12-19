; RUN: opt -passes='lower-trapping-eh,instcombine' -S < %s | FileCheck %s

; Local.cpp::wouldInstructionBeTriviallyDead must NOT delete
; potentially faulting instructions under async-EH:
; (1) constrained FP intrinsics with fpexcept.maytrap
; (2) extern_weak constant global loads (symbol may be null -> AV)

@weak_ro = extern_weak constant i32, align 4

declare double @llvm.experimental.constrained.fdiv.f64(double, double, metadata, metadata)

define void @test_constrained_fdiv_dead(double %a, double %b) "async-exceptions" strictfp {
entry:
  %dead = call double @llvm.experimental.constrained.fdiv.f64(double %a, double %b, metadata !"round.tonearest", metadata !"fpexcept.maytrap") strictfp
  ret void
}

define void @test_extern_weak_const_load_dead() "async-exceptions" {
entry:
  %dead = load i32, ptr @weak_ro, align 4
  ret void
}

; CHECK-LABEL: define void @test_constrained_fdiv_dead(
; CHECK: call double @llvm.experimental.constrained.fdiv.f64

; CHECK-LABEL: define void @test_extern_weak_const_load_dead(
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 @weak_ro)
