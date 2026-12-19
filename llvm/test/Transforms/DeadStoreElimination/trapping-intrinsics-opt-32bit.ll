; RUN: opt -passes=dse -S %s | FileCheck %s

target datalayout = "e-m:e-p:32:32-Fi8-i64:64-v128:64:128-a:0:32-n32-S64"

declare void @llvm.trapping.store.f64.p0(double, ptr)
declare void @llvm.trapping.store.i32.p0(i32, ptr)

; Negative: on 32-bit targets, a 64-bit double store exceeds pointer width and
; may expand into two 32-bit stores that fault across a page boundary.
define void @no_dse_double_on_32bit(ptr %p) {
; CHECK-LABEL: define void @no_dse_double_on_32bit(
; CHECK: call void @llvm.trapping.store.f64.p0(double 1.000000e+00, ptr align 8 %p)
; CHECK: call void @llvm.trapping.store.f64.p0(double 2.000000e+00, ptr align 8 %p)
  call void @llvm.trapping.store.f64.p0(double 1.0, ptr align 8 %p)
  call void @llvm.trapping.store.f64.p0(double 2.0, ptr align 8 %p)
  ret void
}

; Naturally-aligned 32-bit store on a 32-bit target is still eliminated.
define void @dse_i32_on_32bit(ptr %p) {
; CHECK-LABEL: define void @dse_i32_on_32bit(
; CHECK-NOT: i32 1
; CHECK: call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  ret void
}
