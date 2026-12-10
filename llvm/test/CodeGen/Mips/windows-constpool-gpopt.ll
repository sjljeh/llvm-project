; Verify COFF targets never cast TargetLoweringObjectFileCOFF* to
; MipsTargetObjectFile* on constant pool or global loads, even with -mgpopt.
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mattr=+noabicalls -mgpopt -O2 < %s \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mattr=+noabicalls -mgpopt -O2 \
; RUN:   -filetype=obj < %s -o /dev/null

@g_small = dso_local global i32 42, align 4

; CHECK-LABEL: load_fp_and_global:
; CHECK-NOT: %gp_rel
; CHECK-DAG: %hi(
; CHECK-DAG: %lo(
define dso_local double @load_fp_and_global(double %x) {
entry:
  %v = load i32, ptr @g_small, align 4
  %d = sitofp i32 %v to double
  %add = fadd double %x, 3.141592653589793116e+00
  %res = fadd double %add, %d
  ret double %res
}
