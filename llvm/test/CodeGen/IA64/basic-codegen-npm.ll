; RUN: llc -mtriple=ia64-pc-windows-msvc -verify-machineinstrs %s -o - | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -enable-new-pm -verify-machineinstrs %s -o - | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -verify-machineinstrs %s -o - | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -enable-new-pm -verify-machineinstrs %s -o - | FileCheck %s --check-prefix=ELF

@g_small = global i64 42, align 8
@g_big = global [4 x i64] [i64 1, i64 2, i64 3, i64 4], align 8

define i64 @leaf_arith(i64 %a, i64 %b) {
entry:
  %mul5 = mul i64 %a, 5
  %mul_gen = mul i64 %mul5, %b
  %sdiv = sdiv i64 %mul_gen, %b
  %cmp = icmp slt i64 %a, %b
  %sel = select i1 %cmp, i64 %sdiv, i64 %mul5
  ret i64 %sel
}

define double @fp_math(double %x, double %y) {
entry:
  %sum = fadd double %x, %y
  %quot = fdiv double %sum, %y
  ret double %quot
}

define i64 @caller_and_indirect(i64 %a, i64 %b, ptr %fn) {
entry:
  %r1 = call i64 @leaf_arith(i64 %a, i64 %b)
  %r2 = call i64 %fn(i64 %r1, i64 %b)
  %g1 = load i64, ptr @g_small, align 8
  %p2 = getelementptr [4 x i64], ptr @g_big, i64 0, i64 2
  %g2 = load i64, ptr %p2, align 8
  %sum = add i64 %r2, %g1
  %tot = add i64 %sum, %g2
  ret i64 %tot
}

; WIN-LABEL: .leaf_arith:
; WIN-DAG: shladd
; WIN-DAG: xmpy.l
; WIN-DAG: break.m 1
; WIN: frcpa.s1
; WIN: br.ret.sptk.many b0

; WIN-LABEL: .fp_math:
; WIN: fma.d.s0
; WIN: frcpa.s0
; WIN: fma.d.s0
; WIN: br.ret.sptk.many b0

; WIN-LABEL: .caller_and_indirect:
; WIN: alloc r35 = ar.pfs,
; WIN: br.call.sptk.many b0 = .leaf_arith
; WIN: br.call.sptk.many b0 = b6
; WIN: br.ret.sptk.many b0

; ELF-LABEL: leaf_arith:
; ELF: shladd
; ELF: xmpy.l
; ELF: frcpa.s1
; ELF: br.ret.sptk.many b0

; ELF-LABEL: fp_math:
; ELF: fma.d.s0
; ELF: frcpa.s0
; ELF: br.ret.sptk.many b0

; ELF-LABEL: caller_and_indirect:
; ELF: alloc r35 = ar.pfs,
; ELF: br.call.sptk.many b0 = leaf_arith
; ELF: br.call.sptk.many b0 = b6
; ELF: br.ret.sptk.many b0
