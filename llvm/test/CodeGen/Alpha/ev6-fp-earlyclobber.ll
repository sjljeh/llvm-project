; RUN: llc -mtriple=alpha64-pc-windows-msvc -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s

; Alpha ARM 4.7.7.3: for any /s software-completion FP instruction on ALL Alpha
; generations (including EV6/EV67), destination Fc must never alias Fa or Fb.
define i64 @ev6_fp_no_self_overwrite(double %d) {
; CHECK-LABEL: ev6_fp_no_self_overwrite:
; CHECK-NOT:   {{addt|subt|mult|divt}}/su $f[[R1:[0-9]+]],$f{{[0-9]+}},$f[[R1]]
; CHECK-NOT:   {{addt|subt|mult|divt}}/su $f{{[0-9]+}},$f[[R2:[0-9]+]],$f[[R2]]
; CHECK-NOT:   cvttq/svc $f[[R3:[0-9]+]],$f[[R3]]
; CHECK:       divt/su
; CHECK:       cvttq/svc
; CHECK:       ret
  %a = fadd double %d, 1.5
  %b = fsub double %d, 0.5
  %q = fdiv double %a, %b
  %r = fptosi double %q to i64
  ret i64 %r
}
