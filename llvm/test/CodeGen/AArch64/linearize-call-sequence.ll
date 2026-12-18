; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s

declare double @llvm.pow.f64(double, double)
declare i64 @readnone_ptr(ptr) memory(none)

; Ensure ScheduleDAGLinearize closes dynamic alloca's unglued CALLSEQ_END
; before opening an unchained libcall or memory(none) call on AArch64.
define void @alloca_pow_store(i32 %n, double %z, ptr %out) {
; CHECK-LABEL: alloca_pow_store:
; CHECK:       bl __chkstk
; CHECK:       bl pow
  %buf = alloca i8, i32 %n
  %i = ptrtoint ptr %buf to i64
  %d = sitofp i64 %i to double
  %y = call double @llvm.pow.f64(double %d, double %z)
  store double %y, ptr %out
  ret void
}

define void @aligned_alloca_readnone(i32 %n, ptr %out) {
; CHECK-LABEL: aligned_alloca_readnone:
; CHECK:       bl __chkstk
; CHECK:       bl readnone_ptr
  %buf = alloca i8, i32 %n, align 64
  %h = call i64 @readnone_ptr(ptr %buf)
  store i64 %h, ptr %out
  ret void
}
