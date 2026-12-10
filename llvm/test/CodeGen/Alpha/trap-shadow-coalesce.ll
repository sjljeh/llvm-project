; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev5 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev5 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6

; Two independent trapping IEEE FP operations writing distinct registers
; coalesce under a single trapb on pre-EV6 CPUs (Alpha ARM 4.7.7.3).
define { double, double } @coalesce_two_fp_ops(double %a, double %b, double %c, double %d) {
; EV4-LABEL: coalesce_two_fp_ops:
; EV4:       {{addt/su|mult/su}}
; EV4-NOT:   trapb
; EV4:       {{addt/su|mult/su}}
; EV4:       trapb
; EV4-NOT:   trapb
; EV4:       ret
; EV6-LABEL: coalesce_two_fp_ops:
; EV6-NOT:   trapb
; EV6:       ret
  %s1 = fadd double %a, %b
  %s2 = fmul double %c, %d
  %r0 = insertvalue { double, double } poison, double %s1, 0
  %r1 = insertvalue { double, double } %r0, double %s2, 1
  ret { double, double } %r1
}

; A memory store inside an open trap shadow must close the shadow with trapb
; before the store (and not emit a redundant second trapb before ret).
define void @close_before_store(double %a, double %b, ptr %dst) {
; EV4-LABEL: close_before_store:
; EV4:       addt/su
; EV4:       trapb
; EV4:       stt
; EV4-NOT:   trapb
; EV4:       ret
; EV6-LABEL: close_before_store:
; EV6-NOT:   trapb
; EV6:       addt/su
; EV6:       stt
; EV6-NOT:   trapb
; EV6:       ret
  %s = fadd double %a, %b
  store double %s, ptr %dst, align 8
  ret void
}

; A self-modifying instruction (fcmovne ties $RFALSE = $RDEST) inside an open
; trap shadow must close the shadow with trapb beforehand to preserve restart
; idempotency at trigger_PC + 4.
define double @close_before_selfmod(double %a, double %b, double %x, double %y) {
; EV4-LABEL: close_before_selfmod:
; EV4:       cmptlt/su
; EV4:       trapb
; EV4:       {{fcmoveq|fcmovne}}
; EV4-NOT:   trapb
; EV4:       ret
; EV6-LABEL: close_before_selfmod:
; EV6-NOT:   trapb
; EV6:       cmptlt/su
; EV6:       {{fcmoveq|fcmovne}}
; EV6-NOT:   trapb
; EV6:       ret
  %c = fcmp olt double %a, %b
  %r = select i1 %c, double %x, double %y
  ret double %r
}

; Under strictfp, even EV6+ (with hardware precise traps) emits trapb.
define double @strictfp_ev6(double %a, double %b) strictfp {
; EV4-LABEL: strictfp_ev6:
; EV4:       addt/su
; EV4:       trapb
; EV4:       ret
; EV6-LABEL: strictfp_ev6:
; EV6:       addt/su
; EV6:       trapb
; EV6:       ret
  %r = fadd double %a, %b
  ret double %r
}

; On pre-EV6 CPUs (Alpha ARM 4.7.7.3), a trapping FP instruction must never
; overwrite one of its own source registers (Fc != Fa && Fc != Fb).
define double @no_self_overwrite_ev4(double %a, double %b) {
; EV4-LABEL: no_self_overwrite_ev4:
; EV4-NOT:   addt/su $f[[R1:[0-9]+]],$f{{[0-9]+}},$f[[R1]]
; EV4-NOT:   addt/su $f{{[0-9]+}},$f[[R2:[0-9]+]],$f[[R2]]
; EV4:       addt/su
; EV4:       trapb
; EV4:       ret
  %s1 = fadd double %a, %b
  %s2 = fadd double %s1, %a
  %s3 = fadd double %s2, %b
  ret double %s3
}
