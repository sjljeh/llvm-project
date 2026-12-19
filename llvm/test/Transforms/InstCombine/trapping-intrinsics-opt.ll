; RUN: opt -passes=instcombine -S %s | FileCheck %s

declare i32 @llvm.trapping.sdiv.i32(i32, i32)
declare i32 @llvm.trapping.udiv.i32(i32, i32)
declare i32 @llvm.trapping.srem.i32(i32, i32)
declare i32 @llvm.trapping.urem.i32(i32, i32)
declare i32 @llvm.trapping.load.i32.p0(ptr)
declare void @llvm.trapping.store.i32.p0(i32, ptr)
declare void @llvm.trapping.memcpy.p0.p0.i64(ptr, ptr, i64)
declare void @llvm.trapping.memset.p0.i64(ptr, i8, i64)
declare void @escape(ptr)

; Safe non-zero constant divisor lowers to plain udiv -> lshr.
define i32 @safe_const_udiv(i32 %x) {
; CHECK-LABEL: define i32 @safe_const_udiv(
; CHECK-NOT: @llvm.trapping
; CHECK: lshr i32 %x, 2
  %q = call i32 @llvm.trapping.udiv.i32(i32 %x, i32 4)
  ret i32 %q
}

; Safe non-zero/non-(-1) constant signed divisor lowers to plain sdiv.
define i32 @safe_const_sdiv(i32 %x) {
; CHECK-LABEL: define i32 @safe_const_sdiv(
; CHECK-NOT: @llvm.trapping
; CHECK: sdiv i32 %x, 3
  %q = call i32 @llvm.trapping.sdiv.i32(i32 %x, i32 3)
  ret i32 %q
}

; Negative: divisor 0 or signed divisor -1 or non-constant divisor must stay trapping!
define i32 @unsafe_divisors(i32 %a, i32 %b) {
; CHECK-LABEL: define i32 @unsafe_divisors(
; CHECK: %q1 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
; CHECK: %q2 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 -1)
; CHECK: %q3 = call i32 @llvm.trapping.sdiv.i32(i32 0, i32 %b)
  %q1 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
  %q2 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 -1)
  %q3 = call i32 @llvm.trapping.sdiv.i32(i32 0, i32 %b)
  %s1 = add i32 %q1, %q2
  %s2 = add i32 %s1, %q3
  ret i32 %s2
}

; Zero-length trapping memcpy/memset are erased; non-zero remain.
define void @zero_len_memops(ptr %dst, ptr %src) {
; CHECK-LABEL: define void @zero_len_memops(
; CHECK-NOT: i64 0
; CHECK: call void @llvm.trapping.memset.p0.i64(ptr align 1 %dst, i8 0, i64 4)
  call void @llvm.trapping.memcpy.p0.p0.i64(ptr align 1 %dst, ptr align 1 %src, i64 0)
  call void @llvm.trapping.memset.p0.i64(ptr align 1 %dst, i8 0, i64 0)
  call void @llvm.trapping.memset.p0.i64(ptr align 1 %dst, i8 0, i64 4)
  ret void
}

; Provably in-bounds, aligned, non-escaping static alloca in a function without
; EHPads downgrades to plain store/load and folds away to ret %v.
define i32 @safe_local_alloca_post_inline(i32 %v) {
; CHECK-LABEL: define i32 @safe_local_alloca_post_inline(
; CHECK-NOT: @llvm.trapping
; CHECK: ret i32 %v
  %x = alloca i32, align 4
  call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %x)
  %r = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %x)
  ret i32 %r
}

; Negative: escaped static alloca store must stay trapping (Phase-1 SEH filter).
define void @escaped_alloca_stays_trapping(i32 %v) {
; CHECK-LABEL: define void @escaped_alloca_stays_trapping(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %x)
  %x = alloca i32, align 4
  call void @escape(ptr %x)
  call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %x)
  ret void
}
