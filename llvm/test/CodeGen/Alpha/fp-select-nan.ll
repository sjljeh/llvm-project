; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 < %s | FileCheck %s
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -filetype=obj < %s -o /dev/null

; C02: FCMOV must tie $RFALSE = $RDEST, never emitting `fcmovcc $cond, $x, $x`.
define double @select_double_oeq(double %a, double %b, double %t, double %f) {
; CHECK-LABEL: select_double_oeq:
; CHECK-DAG:   cmpteq/su $f16,$f17,[[C:\$f[0-9]+]]
; CHECK-DAG:   cpys $f18,$f18,$f0
; CHECK:       fcmoveq [[C]],$f19,$f0
; CHECK:       ret
  %cmp = fcmp oeq double %a, %b
  %res = select i1 %cmp, double %t, double %f
  ret double %res
}

define float @select_float_olt(double %a, double %b, float %t, float %f) {
; CHECK-LABEL: select_float_olt:
; CHECK-DAG:   cmptlt/su $f16,$f17,[[C:\$f[0-9]+]]
; CHECK-DAG:   cpys $f18,$f18,$f0
; CHECK:       fcmoveq [[C]],$f19,$f0
; CHECK:       ret
  %cmp = fcmp olt double %a, %b
  %res = select i1 %cmp, float %t, float %f
  ret float %res
}

; C04: fcmp one must be false on NaN: use (a < b) + (b < a), not !cmpteq.
define i64 @fcmp_one(double %a, double %b) {
; CHECK-LABEL: fcmp_one:
; CHECK-DAG:   cmptlt/su $f16,$f17,
; CHECK-DAG:   cmptlt/su $f17,$f16,
; CHECK:       addt/su
; CHECK-NOT:   cmpteq/su
; CHECK:       ret
  %cmp = fcmp one double %a, %b
  %res = zext i1 %cmp to i64
  ret i64 %res
}

; C04: unordered select (ult) must use fcmoveq on complementary ordered compare.
define double @select_double_ult(double %a, double %b, double %t, double %f) {
; CHECK-LABEL: select_double_ult:
; CHECK:       cmptle/su $f17,$f16,[[C:\$f[0-9]+]]
; CHECK:       fcmovne [[C]],$f19,$f0
; CHECK:       ret
  %cmp = fcmp ult double %a, %b
  %res = select i1 %cmp, double %t, double %f
  ret double %res
}

; C04: branch on olt against 0.0 must not use bare fblt (which mishandles -NaN).
define i64 @branch_olt_zero(double %a) {
; CHECK-LABEL: branch_olt_zero:
; CHECK-NOT:   fblt
; CHECK:       cmptlt/su
; CHECK:       ret
  %cmp = fcmp olt double %a, 0.0
  br i1 %cmp, label %yes, label %no
yes:
  ret i64 1
no:
  ret i64 0
}
