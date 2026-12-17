; RUN: llc -mtriple=alpha64-pc-windows-msvc -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s

; Converting double/float to u64 must execute only a single cvttq/svc on a value
; shifted into [0, 2^63), never two unconditional cvttq/svc instructions that
; trap for inputs in [2^63, 2^64).
define i64 @double_to_u64(double %x) {
; CHECK-LABEL: double_to_u64:
; CHECK:       subt/su
; CHECK-DAG:   sll {{.*}},63,
; CHECK-DAG:   cvttq/svc
; CHECK-NOT:   cvttq/svc
; CHECK:       xor
; CHECK:       ret
  %r = fptoui double %x to i64
  ret i64 %r
}

define i64 @float_to_u64(float %x) {
; CHECK-LABEL: float_to_u64:
; CHECK:       subt/su
; CHECK-DAG:   sll {{.*}},63,
; CHECK-DAG:   cvttq/svc
; CHECK-NOT:   cvttq/svc
; CHECK:       xor
; CHECK:       ret
  %r = fptoui float %x to i64
  ret i64 %r
}
