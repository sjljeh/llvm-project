; RUN: opt -passes=dse -S %s | FileCheck %s

declare void @llvm.trapping.store.i32.p0(i32, ptr)
declare i32 @llvm.trapping.load.i32.p0(ptr)
declare void @free(ptr)

; Back-to-back trapping.store to the same pointer with only pure arithmetic
; between them: first store is dead because second store traps identically.
define void @dse_back_to_back_trapping_store(ptr %p, i32 %a) {
; CHECK-LABEL: define void @dse_back_to_back_trapping_store(
; CHECK-NOT: i32 1
; CHECK: call void @llvm.trapping.store.i32.p0(i32 %b, ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
  %b = add i32 %a, 2
  call void @llvm.trapping.store.i32.p0(i32 %b, ptr align 4 %p)
  ret void
}

; Negative: intervening trapping.load (mayThrow/mayRead) blocks DSE.
define i32 @no_dse_across_trapping_load(ptr %p, ptr %q) {
; CHECK-LABEL: define i32 @no_dse_across_trapping_load(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
; CHECK: %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %q)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
  %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %q)
  call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  ret i32 %v
}

; Negative: weaker alignment on second store (align 4 < align 8) blocks DSE.
define void @no_dse_weaker_align(ptr %p) {
; CHECK-LABEL: define void @no_dse_weaker_align(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 1, ptr align 8 %p)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 8 %p)
  call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  ret void
}

; Negative: trapping.store before free(p) MUST NOT be eliminated (p may be null!).
define void @no_dse_before_free(ptr %p) {
; CHECK-LABEL: define void @no_dse_before_free(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
; CHECK: call void @free(ptr %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
  call void @free(ptr %p)
  ret void
}

; Negative: stricter alignment on second store (align 1 -> align 4) MUST NOT
; eliminate the first store (misaligned address faults only on the second).
define void @no_dse_stricter_align(ptr %p) {
; CHECK-LABEL: define void @no_dse_stricter_align(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 1, ptr align 1 %p)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 1 %p)
  call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  ret void
}

%padded = type { i8, i32 }
declare void @llvm.trapping.store.i64.p0(i64, ptr)
declare void @llvm.trapping.store.s_paddeds.p0(%padded, ptr)

; Negative: padded struct store does not overwrite all bytes of an i64 store.
define void @no_dse_padded_struct(ptr %p, i64 %full, %padded %s) {
; CHECK-LABEL: define void @no_dse_padded_struct(
; CHECK: call void @llvm.trapping.store.i64.p0(i64 %full, ptr align 4 %p)
; CHECK: call void @llvm.trapping.store.s_paddeds.p0(%padded %s, ptr align 4 %p)
  call void @llvm.trapping.store.i64.p0(i64 %full, ptr align 4 %p)
  call void @llvm.trapping.store.s_paddeds.p0(%padded %s, ptr align 4 %p)
  ret void
}

; Negative: under-aligned scalar stores (align < store size) may split into
; multiple accesses on strict-alignment targets and partially fault.
define void @no_dse_underaligned_scalar(ptr %p) {
; CHECK-LABEL: define void @no_dse_underaligned_scalar(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 1, ptr align 1 %p)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 2, ptr align 1 %p)
  call void @llvm.trapping.store.i32.p0(i32 1, ptr align 1 %p)
  call void @llvm.trapping.store.i32.p0(i32 2, ptr align 1 %p)
  ret void
}

declare void @llvm.trapping.store.f64.p0(double, ptr)

; On 64-bit targets, naturally-aligned double (8 bytes == pointer size) is safe.
define void @dse_aligned_double_64bit(ptr %p) {
; CHECK-LABEL: define void @dse_aligned_double_64bit(
; CHECK-NOT: 1.000000e+00
; CHECK: call void @llvm.trapping.store.f64.p0(double 2.000000e+00, ptr align 8 %p)
  call void @llvm.trapping.store.f64.p0(double 1.0, ptr align 8 %p)
  call void @llvm.trapping.store.f64.p0(double 2.0, ptr align 8 %p)
  ret void
}
