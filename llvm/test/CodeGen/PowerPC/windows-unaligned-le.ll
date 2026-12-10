; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; 32-bit little-endian PowerPC processors implement LE mode via address munging
; and raise 0x00600 Alignment exceptions on unaligned multi-byte accesses.
; Verify misaligned integer/FP loads, stores, and memcpy expand to naturally
; aligned byte accesses, while naturally aligned accesses still use word ops.

define i16 @load_u16_unaligned(ptr %p) {
; CHECK-LABEL: ..load_u16_unaligned:
; CHECK-NOT:   lhz
; CHECK:       lbz
; CHECK:       lbz
; CHECK:       blr
  %v = load i16, ptr %p, align 1
  ret i16 %v
}

define i32 @load_u32_unaligned(ptr %p) {
; CHECK-LABEL: ..load_u32_unaligned:
; CHECK-NOT:   lwz
; CHECK-NOT:   lhz
; CHECK:       lbz
; CHECK:       lbz
; CHECK:       lbz
; CHECK:       lbz
; CHECK:       blr
  %v = load i32, ptr %p, align 1
  ret i32 %v
}

define void @store_u32_unaligned(ptr %p, i32 %v) {
; CHECK-LABEL: ..store_u32_unaligned:
; CHECK-NOT:   stw
; CHECK-NOT:   sth
; CHECK:       stb
; CHECK:       stb
; CHECK:       stb
; CHECK:       stb
; CHECK:       blr
  store i32 %v, ptr %p, align 1
  ret void
}

define double @load_f64_unaligned(ptr %p) {
; CHECK-LABEL: ..load_f64_unaligned:
; CHECK-NOT:   lfd {{[0-9]+}}, {{[0-9]+}}(3)
; CHECK-NOT:   lwz {{[0-9]+}}, {{[0-9]+}}(3)
; CHECK:       lbz
; CHECK:       blr
  %v = load double, ptr %p, align 1
  ret double %v
}

define void @memcpy_unaligned(ptr %dst, ptr %src) {
; CHECK-LABEL: ..memcpy_unaligned:
; CHECK-NOT:   lwz
; CHECK-NOT:   stw
; CHECK-NOT:   lhz
; CHECK-NOT:   sth
; CHECK:       lbz
; CHECK:       stb
; CHECK:       blr
  call void @llvm.memcpy.p0.p0.i32(ptr align 1 %dst, ptr align 1 %src, i32 8, i1 false)
  ret void
}

define i32 @load_u32_aligned(ptr %p) {
; CHECK-LABEL: ..load_u32_aligned:
; CHECK:       lwz 3, 0(3)
; CHECK:       blr
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

declare void @llvm.memcpy.p0.p0.i32(ptr noalias nocapture writeonly, ptr noalias nocapture readonly, i32, i1 immarg)
