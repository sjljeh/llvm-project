; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | \
; RUN:   FileCheck %s \
; RUN:     --implicit-check-not=__divdi3 --implicit-check-not=__moddi3 \
; RUN:     --implicit-check-not=__udivdi3 --implicit-check-not=__umoddi3 \
; RUN:     --implicit-check-not=__fixdfdi --implicit-check-not=__fixunsdfdi \
; RUN:     --implicit-check-not=__fixsfdi --implicit-check-not=__fixunssfdi \
; RUN:     --implicit-check-not=__floatdidf --implicit-check-not=__floatundidf \
; RUN:     --implicit-check-not=__floatdisf --implicit-check-not=__floatundisf

; CHECK-LABEL: ..test_sdiv64:
; CHECK:       bl ..__i64div
define i64 @test_sdiv64(i64 %a, i64 %b) {
  %r = sdiv i64 %a, %b
  ret i64 %r
}

; CHECK-LABEL: ..test_srem64:
; CHECK:       bl ..__i64rem
define i64 @test_srem64(i64 %a, i64 %b) {
  %r = srem i64 %a, %b
  ret i64 %r
}

; CHECK-LABEL: ..test_udiv64:
; CHECK:       bl ..__u64div
define i64 @test_udiv64(i64 %a, i64 %b) {
  %r = udiv i64 %a, %b
  ret i64 %r
}

; CHECK-LABEL: ..test_urem64:
; CHECK:       bl ..__u64rem
define i64 @test_urem64(i64 %a, i64 %b) {
  %r = urem i64 %a, %b
  ret i64 %r
}

; CHECK-LABEL: ..test_dtoi64:
; CHECK:       bl ..__dtoi64
define i64 @test_dtoi64(double %x) {
  %r = fptosi double %x to i64
  ret i64 %r
}

; CHECK-LABEL: ..test_dtou64:
; CHECK:       bl ..__dtou64
define i64 @test_dtou64(double %x) {
  %r = fptoui double %x to i64
  ret i64 %r
}

; CHECK-LABEL: ..test_ftoi64:
; CHECK:       bl ..__dtoi64
define i64 @test_ftoi64(float %x) {
  %r = fptosi float %x to i64
  ret i64 %r
}

; CHECK-LABEL: ..test_ftou64:
; CHECK:       bl ..__dtou64
define i64 @test_ftou64(float %x) {
  %r = fptoui float %x to i64
  ret i64 %r
}

; CHECK-LABEL: ..test_i64tod:
; CHECK:       bl ..__i64tod
define double @test_i64tod(i64 %x) {
  %r = sitofp i64 %x to double
  ret double %r
}

; CHECK-LABEL: ..test_u64tod:
; CHECK:       bl ..__u64tod
define double @test_u64tod(i64 %x) {
  %r = uitofp i64 %x to double
  ret double %r
}

; CHECK-LABEL: ..test_i64tof:
; CHECK:       bl ..__i64tod
; CHECK:       frsp 1, 1
define float @test_i64tof(i64 %x) {
  %r = sitofp i64 %x to float
  ret float %r
}

; CHECK-LABEL: ..test_u64tof:
; CHECK:       bl ..__u64tod
; CHECK:       frsp 1, 1
define float @test_u64tof(i64 %x) {
  %r = uitofp i64 %x to float
  ret float %r
}
