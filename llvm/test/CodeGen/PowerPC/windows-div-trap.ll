; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; PowerPC divw/divwu does not trap on divide-by-zero. On Windows PowerPC,
; integer division emits twi 6, r_divisor, 0 (TO=6) so divide-by-zero traps
; cleanly with STATUS_INTEGER_DIVIDE_BY_ZERO.

define i32 @sdiv_trap(i32 %a, i32 %b) {
; CHECK-LABEL: ..sdiv_trap:
; CHECK:       divw 3, 3, 4
; CHECK-NEXT:  twi 6, 4, 0
; CHECK-NEXT:  blr
  %q = sdiv i32 %a, %b
  ret i32 %q
}

define i32 @udiv_trap(i32 %a, i32 %b) {
; CHECK-LABEL: ..udiv_trap:
; CHECK:       divwu 3, 3, 4
; CHECK-NEXT:  twi 6, 4, 0
; CHECK-NEXT:  blr
  %q = udiv i32 %a, %b
  ret i32 %q
}

define i32 @srem_trap(i32 %a, i32 %b) {
; CHECK-LABEL: ..srem_trap:
; CHECK:       divw [[Q:[0-9]+]], 3, 4
; CHECK-NEXT:  twi 6, 4, 0
; CHECK:       blr
  %r = srem i32 %a, %b
  ret i32 %r
}

; Ensure PPCMIPeephole does not replace twi 6, reg, 0 with unconditional trap
; when the divisor is a constant zero (e.g., under /EHa).
define i32 @div_by_const_zero(i32 %a) {
; CHECK-LABEL: ..div_by_const_zero:
; CHECK-NOT:   trap
; CHECK:       divw
; CHECK-NEXT:  twi 6, {{[0-9]+}}, 0
; CHECK:       blr
  %slot = alloca i32, align 4
  store volatile i32 0, ptr %slot, align 4
  %z = load volatile i32, ptr %slot, align 4
  %q = sdiv i32 %a, %z
  ret i32 %q
}
