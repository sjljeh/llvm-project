; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify end-to-end IA-64 compilation with MachinePredicateGraph enabled in
; ScheduleDAGInstrs across diamond selects, nested compares, and multi-way
; conditions on both Legacy PM and New PM with -verify-machineinstrs.

; CHECK-LABEL: diamond_select:
; CHECK:       cmp.eq
; CHECK:       br.ret
define i64 @diamond_select(i64 %a, i64 %b, i64 %x, i64 %y) {
entry:
  %c = icmp eq i64 %a, %b
  %t = add i64 %x, 11
  %f = sub i64 %y, 7
  %r = select i1 %c, i64 %t, i64 %f
  ret i64 %r
}

; CHECK-LABEL: nested_predicates:
; CHECK:       br.ret
define i64 @nested_predicates(i64 %a, i64 %b, i64 %c, i64 %x, i64 %y, i64 %z) {
entry:
  %c1 = icmp slt i64 %a, %b
  br i1 %c1, label %then1, label %else1

then1:
  %c2 = icmp eq i64 %b, %c
  br i1 %c2, label %then2, label %else2

then2:
  %v1 = add i64 %x, 3
  br label %join

else2:
  %v2 = add i64 %y, 5
  br label %join

else1:
  %v3 = add i64 %z, 9
  br label %join

join:
  %res = phi i64 [ %v1, %then2 ], [ %v2, %else2 ], [ %v3, %else1 ]
  ret i64 %res
}

; CHECK-LABEL: multiway_or_andcm:
; CHECK:       br.ret
define i64 @multiway_or_andcm(i64 %a, i64 %x, i64 %y) {
entry:
  %c1 = icmp eq i64 %a, 1
  %c2 = icmp eq i64 %a, 2
  %or = or i1 %c1, %c2
  %r = select i1 %or, i64 %x, i64 %y
  ret i64 %r
}
