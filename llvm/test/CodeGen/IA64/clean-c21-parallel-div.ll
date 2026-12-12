; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o - \
; RUN:   | FileCheck %s --check-prefixes=CHECK,IT2
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.it2.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.it2.s -o %t.it2.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs %s -o %t.poulson.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.poulson.s -o %t.poulson.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs %s -o %t.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.npm.s -o %t.npm.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs %s -o %t.o0.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.o0.s -o %t.o0.obj
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.elf.s -o %t.elf.obj

; Verify parallel 2-FMA-per-cycle 32-bit/64-bit integer divide/remainder,
; fused SDIVREM/UDIVREM, zero-divisor trap safety, and IEEE-754 f32/f64 divide.

define i32 @test_sdiv32(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_sdiv32
; Exact 32-bit sequence: +2^-34 bias (0xffdd = 65501), zero-divisor trap,
; fcvt.xf, frcpa.s1, 2 paired FMA cycles + 1 final FMA, fcvt.fx.trunc.s1, getf.sig.
; CHECK:       mov {{r[0-9]+}} = 65501
; CHECK:       (p15) break.m 1
; CHECK-DAG:   setf.exp
; CHECK-DAG:   fcvt.xf
; CHECK-DAG:   fcvt.xf
; CHECK:       frcpa.s1
; IT2:         fnma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; CHECK:       fcvt.fx.trunc.s1
; CHECK:       getf.sig
  %q = sdiv i32 %a, %b
  ret i32 %q
}

define i32 @test_udiv32(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_udiv32
; Zero-extended u32 fits strictly in [0, 2^32 - 1] < 2^63, so fcvt.xf is exact.
; CHECK:       mov {{r[0-9]+}} = 65501
; CHECK:       (p15) break.m 1
; CHECK-DAG:   setf.exp
; CHECK-DAG:   fcvt.xf
; CHECK-DAG:   fcvt.xf
; CHECK:       frcpa.s1
; CHECK:       fcvt.fxu.trunc.s1
; CHECK:       getf.sig
  %q = udiv i32 %a, %b
  ret i32 %q
}

define i64 @test_sdiv32_mixed_i64(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_sdiv32_mixed_i64
; Mixed u32 dividend / s32 divisor inside i64 uses exact 32-bit sequence.
; CHECK:       mov {{r[0-9]+}} = 65501
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK:       fcvt.fx.trunc.s1
  %za = zext i32 %a to i64
  %sb = sext i32 %b to i64
  %q = sdiv i64 %za, %sb
  ret i64 %q
}

define i32 @test_srem32(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_srem32
; Keeps raw divisor FR intact so only 2 setf.sig instructions are emitted.
; CHECK:       mov {{r[0-9]+}} = 65501
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK:       fcvt.fx.trunc.s1
; CHECK:       xmpy.l
; CHECK:       getf.sig
; CHECK:       sub
  %r = srem i32 %a, %b
  ret i32 %r
}

define i32 @test_urem32(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_urem32
; CHECK:       mov {{r[0-9]+}} = 65501
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK:       fcvt.fxu.trunc.s1
; CHECK:       xmpy.l
; CHECK:       getf.sig
; CHECK:       sub
  %r = urem i32 %a, %b
  ret i32 %r
}

define i32 @test_sdivrem32(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_sdivrem32
; Fused SDIVREM32: single frcpa.s1, no redundant setf.sig, getf.sig co-issues
; directly with xmpy.l.
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       frcpa.s1
; CHECK-NOT:   frcpa.s1
; CHECK:       fcvt.fx.trunc.s1
; IT2:         getf.sig
; IT2-NOT:     ;;
; IT2:         xmpy.l
; IT2:         ;;
; CHECK:       sub
  %q = sdiv i32 %a, %b
  %r = srem i32 %a, %b
  %s = add i32 %q, %r
  ret i32 %s
}

define i32 @test_udivrem32(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: .proc .test_udivrem32
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       frcpa.s1
; CHECK-NOT:   frcpa.s1
; CHECK:       fcvt.fxu.trunc.s1
; IT2:         getf.sig
; IT2-NOT:     ;;
; IT2:         xmpy.l
; IT2:         ;;
; CHECK:       sub
  %q = udiv i32 %a, %b
  %r = urem i32 %a, %b
  %s = add i32 %q, %r
  ret i32 %s
}

define i64 @test_sdiv64(i64 %a, i64 %b) nounwind {
; CHECK-LABEL: .proc .test_sdiv64
; 64-bit parallel 2-FMA-per-cycle sequence (5 paired FMA cycles + final FMA).
; Both setf.sig instructions co-issue before (p15) break.m 1.
; CHECK-NOT:   65501
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       fcvt.xf
; CHECK:       fcvt.xf
; CHECK:       frcpa.s1
; IT2:         fnma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fnma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; CHECK:       fma.s1
; CHECK:       fcvt.fx.trunc.s1
; CHECK:       getf.sig
  %q = sdiv i64 %a, %b
  ret i64 %q
}

define i64 @test_udiv64(i64 %a, i64 %b) nounwind {
; CHECK-LABEL: .proc .test_udiv64
; CHECK-NOT:   65501
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK:       fcvt.fxu.trunc.s1
; CHECK:       getf.sig
  %q = udiv i64 %a, %b
  ret i64 %q
}

define i64 @test_srem64(i64 %a, i64 %b) nounwind {
; CHECK-LABEL: .proc .test_srem64
; CHECK-NOT:   65501
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK:       fcvt.fx.trunc.s1
; CHECK:       xmpy.l
; CHECK:       getf.sig
; CHECK:       sub
  %r = srem i64 %a, %b
  ret i64 %r
}

define i64 @test_urem64(i64 %a, i64 %b) nounwind {
; CHECK-LABEL: .proc .test_urem64
; CHECK-NOT:   65501
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK:       fcvt.fxu.trunc.s1
; CHECK:       xmpy.l
; CHECK:       getf.sig
; CHECK:       sub
  %r = urem i64 %a, %b
  ret i64 %r
}

define i64 @test_sdivrem64(i64 %a, i64 %b) nounwind {
; CHECK-LABEL: .proc .test_sdivrem64
; Fused SDIVREM64: single frcpa.s1, no redundant setf.sig, getf.sig | xmpy.l.
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK-NOT:   frcpa.s1
; CHECK:       fcvt.fx.trunc.s1
; IT2:         getf.sig
; IT2-NOT:     ;;
; IT2:         xmpy.l
; IT2:         ;;
; CHECK:       sub
  %q = sdiv i64 %a, %b
  %r = srem i64 %a, %b
  %s = add i64 %q, %r
  ret i64 %s
}

define i64 @test_udivrem64(i64 %a, i64 %b) nounwind {
; CHECK-LABEL: .proc .test_udivrem64
; CHECK:       setf.sig
; CHECK:       setf.sig
; CHECK-NOT:   setf.sig
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
; CHECK-NOT:   frcpa.s1
; CHECK:       fcvt.fxu.trunc.s1
; IT2:         getf.sig
; IT2-NOT:     ;;
; IT2:         xmpy.l
; IT2:         ;;
; CHECK:       sub
  %q = udiv i64 %a, %b
  %r = urem i64 %a, %b
  %s = add i64 %q, %r
  ret i64 %s
}

define i32 @test_const_divrem_no_frcpa(i32 %a) nounwind {
; CHECK-LABEL: .proc .test_const_divrem_no_frcpa
; Constant-divisor div+rem must still strength-reduce via magic multiply
; without emitting frcpa.s1.
; CHECK-NOT:   frcpa.s1
; CHECK:       br.ret
  %q = sdiv i32 %a, 10
  %r = srem i32 %a, 10
  %s = add i32 %q, %r
  ret i32 %s
}

define i32 @test_guarded_loop_div_no_hoist(i32 %a, i32 %b, i32 %n) nounwind {
; CHECK-LABEL: .proc .test_guarded_loop_div_no_hoist
; Trapping PSEUDO_SDIV32 (hasSideEffects = 1) must NOT be speculatively
; hoisted out of the `if (b != 0)` guard into the loop preheader.
; CHECK:       cmp.eq
; CHECK:       br.cond
; CHECK:       (p15) break.m 1
; CHECK:       frcpa.s1
entry:
  %cmp0 = icmp sgt i32 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  %acc = phi i32 [ 0, %entry ], [ %acc.next, %latch ]
  %nz = icmp ne i32 %b, 0
  br i1 %nz, label %do_div, label %latch

do_div:
  %q = sdiv i32 %a, %b
  %acc.div = add i32 %acc, %q
  br label %latch

latch:
  %acc.next = phi i32 [ %acc, %loop ], [ %acc.div, %do_div ]
  %inc = add nuw nsw i32 %i, 1
  %cont = icmp slt i32 %inc, %n
  br i1 %cont, label %loop, label %exit

exit:
  %res = phi i32 [ 0, %entry ], [ %acc.next, %latch ]
  ret i32 %res
}

define float @test_fdiv_s(float %a, float %b) nounwind {
; CHECK-LABEL: .proc .test_fdiv_s
; Minimum-latency 5-FMA-SG IEEE-754 single divide (4 paired FMA cycles + s0).
; CHECK:       frcpa.s0
; IT2:         fnma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fnma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; CHECK:       fma.s.s0
  %q = fdiv float %a, %b
  ret float %q
}

define float @test_fdiv_s_self_alias(float %a) nounwind {
; CHECK-LABEL: .proc .test_fdiv_s_self_alias
; Self-aliased operands (A == B) must expand cleanly without scratch clashes.
; CHECK:       frcpa.s0
; CHECK:       fma.s.s0
  %q = fdiv float %a, %a
  ret float %q
}

define double @test_fdiv_d(double %a, double %b) nounwind {
; CHECK-LABEL: .proc .test_fdiv_d
; Minimum-latency 7-FMA-SG IEEE-754 double divide (4 paired FMA cycles).
; CHECK:       frcpa.s0
; CHECK:       fnma.s1
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; IT2:         fma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; CHECK:       fma.s1
; IT2:         fma.d.s1
; IT2-NOT:     ;;
; IT2:         fnma.s1
; IT2:         ;;
; IT2:         fnma.s1
; IT2-NOT:     ;;
; IT2:         fma.s1
; IT2:         ;;
; CHECK:       fma.d.s0
  %q = fdiv double %a, %b
  ret double %q
}
