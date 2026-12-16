; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s

%struct.Float1 = type { float }

; Variadic 1-float HFA marked `inreg` returns in s0 on Windows ARM32.
; CHECK-LABEL: ret_inreg_float_var:
; CHECK-NOT:   vmov r0, s0
; CHECK:       vldr s0, [r0]
; CHECK-NEXT:  bx lr
define arm_aapcs_vfpcc inreg %struct.Float1 @ret_inreg_float_var(ptr %p, ...) {
  %v = load float, ptr %p, align 4
  %r = insertvalue %struct.Float1 undef, float %v, 0
  ret %struct.Float1 %r
}

; Variadic scalar float (without `inreg`) returns in r0 on Windows ARM32.
; CHECK-LABEL: ret_scalar_float_var:
; CHECK:       ldr r0, [r0]
; CHECK-NEXT:  bx lr
define arm_aapcs_vfpcc float @ret_scalar_float_var(ptr %p, ...) {
  %v = load float, ptr %p, align 4
  ret float %v
}
