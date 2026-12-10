; REQUIRES: alpha-registered-target, mips-registered-target
; Verify Alpha runtime libcalls (math sqrt/sqrtf on pre-EV6 !HasFIX CPUs) and
; Windows MSVC MIPS 64-bit integer div/rem and int64<->FP CRT helper names.

; RUN: split-file %s %t
; RUN: llc -mtriple=alpha-pc-windows-msvc19.33.0 -target-abi=taso -mcpu=ev4 < %t/alpha.ll \
; RUN:   | FileCheck %s --check-prefix=ALPHA
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33.0 < %t/mips.ll \
; RUN:   | FileCheck %s --check-prefix=MIPS-WIN
; RUN: llc -mtriple=mipsel-unknown-linux-gnu < %t/mips.ll \
; RUN:   | FileCheck %s --check-prefix=MIPS-ELF

;--- alpha.ll
declare float @llvm.sqrt.f32(float)
declare double @llvm.sqrt.f64(double)

; ALPHA-LABEL: test_sqrtf:
; ALPHA:       sqrtf
define float @test_sqrtf(float %x) {
  %r = call float @llvm.sqrt.f32(float %x)
  ret float %r
}

; ALPHA-LABEL: test_sqrt:
; ALPHA:       sqrt
define double @test_sqrt(double %x) {
  %r = call double @llvm.sqrt.f64(double %x)
  ret double %r
}

;--- mips.ll
; MIPS-WIN-LABEL: test_sdiv64:
; MIPS-WIN:       __ll_div
; MIPS-ELF-LABEL: test_sdiv64:
; MIPS-ELF:       __divdi3
define i64 @test_sdiv64(i64 %a, i64 %b) {
  %r = sdiv i64 %a, %b
  ret i64 %r
}

; MIPS-WIN-LABEL: test_srem64:
; MIPS-WIN:       __ll_rem
; MIPS-ELF-LABEL: test_srem64:
; MIPS-ELF:       __moddi3
define i64 @test_srem64(i64 %a, i64 %b) {
  %r = srem i64 %a, %b
  ret i64 %r
}

; MIPS-WIN-LABEL: test_udiv64:
; MIPS-WIN:       __ull_div
; MIPS-ELF-LABEL: test_udiv64:
; MIPS-ELF:       __udivdi3
define i64 @test_udiv64(i64 %a, i64 %b) {
  %r = udiv i64 %a, %b
  ret i64 %r
}

; MIPS-WIN-LABEL: test_urem64:
; MIPS-WIN:       __ull_rem
; MIPS-ELF-LABEL: test_urem64:
; MIPS-ELF:       __umoddi3
define i64 @test_urem64(i64 %a, i64 %b) {
  %r = urem i64 %a, %b
  ret i64 %r
}

; MIPS-WIN-LABEL: test_sitofp_d:
; MIPS-WIN:       __ll_to_d
; MIPS-ELF-LABEL: test_sitofp_d:
; MIPS-ELF:       __floatdidf
define double @test_sitofp_d(i64 %a) {
  %r = sitofp i64 %a to double
  ret double %r
}

; MIPS-WIN-LABEL: test_uitofp_d:
; MIPS-WIN:       __ull_to_d
; MIPS-ELF-LABEL: test_uitofp_d:
; MIPS-ELF:       __floatundidf
define double @test_uitofp_d(i64 %a) {
  %r = uitofp i64 %a to double
  ret double %r
}

; MIPS-WIN-LABEL: test_sitofp_f:
; MIPS-WIN:       __ll_to_f
; MIPS-ELF-LABEL: test_sitofp_f:
; MIPS-ELF:       __floatdisf
define float @test_sitofp_f(i64 %a) {
  %r = sitofp i64 %a to float
  ret float %r
}

; MIPS-WIN-LABEL: test_uitofp_f:
; MIPS-WIN:       __ull_to_f
; MIPS-ELF-LABEL: test_uitofp_f:
; MIPS-ELF:       __floatundisf
define float @test_uitofp_f(i64 %a) {
  %r = uitofp i64 %a to float
  ret float %r
}

; MIPS-WIN-LABEL: test_fptosi_d:
; MIPS-WIN:       __d_to_ll
; MIPS-ELF-LABEL: test_fptosi_d:
; MIPS-ELF:       __fixdfdi
define i64 @test_fptosi_d(double %a) {
  %r = fptosi double %a to i64
  ret i64 %r
}

; MIPS-WIN-LABEL: test_fptoui_d:
; MIPS-WIN:       __d_to_ull
; MIPS-ELF-LABEL: test_fptoui_d:
; MIPS-ELF:       __fixunsdfdi
define i64 @test_fptoui_d(double %a) {
  %r = fptoui double %a to i64
  ret i64 %r
}

; MIPS-WIN-LABEL: test_fptosi_f:
; MIPS-WIN:       __f_to_ll
; MIPS-ELF-LABEL: test_fptosi_f:
; MIPS-ELF:       __fixsfdi
define i64 @test_fptosi_f(float %a) {
  %r = fptosi float %a to i64
  ret i64 %r
}

; MIPS-WIN-LABEL: test_fptoui_f:
; MIPS-WIN:       __f_to_ull
; MIPS-ELF-LABEL: test_fptoui_f:
; MIPS-ELF:       __fixunssfdi
define i64 @test_fptoui_f(float %a) {
  %r = fptoui float %a to i64
  ret i64 %r
}
