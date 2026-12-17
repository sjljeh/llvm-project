; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s --check-prefix=LINUX
; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN

declare double @llvm.ceil.f64(double)
declare double @llvm.pow.f64(double, double)

; Dynamic alloca + unchained libcall must not nest call-frame scopes under
; -pre-RA-sched=linearize on Alpha.
define void @alloca_ceil_store(i32 %n, ptr %out) {
; LINUX-LABEL: alloca_ceil_store:
; LINUX:       ceil
; WIN-LABEL: alloca_ceil_store:
; WIN:         ceil
  %buf = alloca i8, i32 %n
  %i = ptrtoint ptr %buf to i64
  %d = sitofp i64 %i to double
  %y = call double @llvm.ceil.f64(double %d)
  store double %y, ptr %out
  ret void
}

define void @chained_alloca_through_libcall(i32 %n, ptr %out1, ptr %out2) {
; LINUX-LABEL: chained_alloca_through_libcall:
; LINUX:       ceil
; LINUX:       pow
; WIN-LABEL: chained_alloca_through_libcall:
; WIN:         ceil
; WIN:         pow
  %a = alloca i8, i32 %n
  %ia = ptrtoint ptr %a to i64
  %da = sitofp i64 %ia to double
  %y = call double @llvm.ceil.f64(double %da)
  %m = fptosi double %y to i32
  %m2 = and i32 %m, 63
  %b = alloca i8, i32 %m2, align 32
  %ib = ptrtoint ptr %b to i64
  %db = sitofp i64 %ib to double
  %p = call double @llvm.pow.f64(double %da, double %db)
  store double %p, ptr %out1
  store ptr %b, ptr %out2
  ret void
}
