; RUN: %if arm-registered-target %{ opt -mtriple=thumbv7-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=thumbv7-pc-windows-msvc -O2 -stop-after=finalize-isel | FileCheck %s --check-prefix=ARM32 %}
; RUN: %if alpha-registered-target %{ opt -mtriple=alpha-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs | FileCheck %s --check-prefix=ALPHA %}
; RUN: %if alpha-registered-target %{ opt -mtriple=alpha64-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=alpha64-pc-windows-msvc -O2 -verify-machineinstrs | FileCheck %s --check-prefix=ALPHA %}
; RUN: %if ia64-registered-target %{ opt -mtriple=ia64-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs | FileCheck %s --check-prefix=IA64 %}

; Verify strictfp constrained FP comparisons lower cleanly without crashing on
; Alpha and IA64, and preserve mayRaiseFPException (no `nofpexcept` flag) on
; ARM32 VFP VCMPED.

define i1 @strict_fcmp_olt(double %a, double %b) "async-exceptions" {
; ARM32-LABEL: name: strict_fcmp_olt
; ARM32-NOT:   nofpexcept VCMPED
; ARM32:       VCMPED
;
; ALPHA-LABEL: strict_fcmp_olt:
; ALPHA:       cmptlt/su
;
; IA64-LABEL: strict_fcmp_olt:
; IA64:       fcmp.lt.unc.s0
  %c = fcmp olt double %a, %b
  ret i1 %c
}

define i1 @strict_fcmp_one(double %a, double %b) "async-exceptions" {
; ARM32-LABEL: name: strict_fcmp_one
; ARM32-NOT:   nofpexcept VCMPD
; ARM32:       VCMPD
;
; ALPHA-LABEL: strict_fcmp_one:
; ALPHA:       cmptlt/su
;
; IA64-LABEL: strict_fcmp_one:
; IA64:       fcmp.lt.unc.s0
  %c = fcmp one double %a, %b
  ret i1 %c
}
