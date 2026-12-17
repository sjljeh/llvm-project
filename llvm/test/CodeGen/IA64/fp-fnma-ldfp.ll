; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o - \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs %s -o - \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.obj %t.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs %s -o %t.poulson.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.poulson.obj %t.poulson.s

; Verify IA-64 FP silicon idioms:
;   1. IEEE-754 exact fneg / -1.0 folding into fnma / fms / fma without
;      4-cycle fmerge.ns, plus strict signed-zero negative guards without nsz.
;   2. Statically aligned contiguous FP load pairing into ldfps / ldfpd (both
;      Form M11 non-inc and Form M12 post-inc `, 8` / `, 16`), with opposite
;      even/odd FR target parity verified by llvm-ias -N so, plus strict
;      negative guards for under-aligned, volatile, atomic, and aliasing-store
;      cases.

declare float @llvm.fma.f32(float, float, float) nounwind readnone
declare double @llvm.fma.f64(double, double, double) nounwind readnone

; ---------------------------------------------------------------------------
; 1. Positive IEEE-754 exact fneg / -1.0 folding (strict FP, no fast-math)
; ---------------------------------------------------------------------------

define float @test_fmul_fneg_lhs_f32(float %a, float %b) nounwind {
; CHECK-LABEL: .proc .test_fmul_fneg_lhs_f32
; CHECK-NOT:   fmerge.ns
; CHECK:       fnma.s.s0 f8 = f8, f9, f0
; CHECK:       br.ret.sptk.many b0
  %na = fneg float %a
  %r = fmul float %na, %b
  ret float %r
}

define double @test_fmul_fneg_rhs_f64(double %a, double %b) nounwind {
; CHECK-LABEL: .proc .test_fmul_fneg_rhs_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       fnma.d.s0 f8 = f8, f9, f0
; CHECK:       br.ret.sptk.many b0
  %nb = fneg double %b
  %r = fmul double %a, %nb
  ret double %r
}

define float @test_fneg_fmul_f32(float %a, float %b) nounwind {
; CHECK-LABEL: .proc .test_fneg_fmul_f32
; CHECK-NOT:   fmerge.ns
; CHECK:       fnma.s.s0 f8 = f8, f9, f0
; CHECK:       br.ret.sptk.many b0
  %m = fmul float %a, %b
  %r = fneg float %m
  ret float %r
}

define double @test_fadd_neg1_f64(double %a) nounwind {
; CHECK-LABEL: .proc .test_fadd_neg1_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       fms.d.s0 f8 = f8, f1, f1
; CHECK:       br.ret.sptk.many b0
  %r = fadd double %a, -1.000000e+00
  ret double %r
}

define double @test_fsub_neg1_f64(double %a) nounwind {
; CHECK-LABEL: .proc .test_fsub_neg1_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       fma.d.s0 f8 = f8, f1, f1
; CHECK:       br.ret.sptk.many b0
  %r = fsub double %a, -1.000000e+00
  ret double %r
}

define float @test_fadd_fneg_f32(float %a, float %b) nounwind {
; CHECK-LABEL: .proc .test_fadd_fneg_f32
; CHECK-NOT:   fmerge.ns
; CHECK:       fms.s.s0 f8 = f8, f1, f9
; CHECK:       br.ret.sptk.many b0
  %nb = fneg float %b
  %r = fadd float %a, %nb
  ret float %r
}

define double @test_fsub_fneg_f64(double %a, double %b) nounwind {
; CHECK-LABEL: .proc .test_fsub_fneg_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       fma.d.s0 f8 = f8, f1, f9
; CHECK:       br.ret.sptk.many b0
  %nb = fneg double %b
  %r = fsub double %a, %nb
  ret double %r
}

define double @test_fma_neg1_addend_f64(double %a, double %b) nounwind {
; CHECK-LABEL: .proc .test_fma_neg1_addend_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       fms.d.s0 f8 = f8, f9, f1
; CHECK:       br.ret.sptk.many b0
  %r = call double @llvm.fma.f64(double %a, double %b, double -1.000000e+00)
  ret double %r
}

define double @test_fma_neg1_mul_f64(double %a, double %c) nounwind {
; CHECK-LABEL: .proc .test_fma_neg1_mul_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       {{fms|fnma}}.d.s0 f8 =
; CHECK:       br.ret.sptk.many b0
  %r = call double @llvm.fma.f64(double %a, double -1.000000e+00, double %c)
  ret double %r
}

define double @test_fpext_fneg_f32_to_f64(float %a) nounwind {
; CHECK-LABEL: .proc .test_fpext_fneg_f32_to_f64
; CHECK-NOT:   fmerge.ns
; CHECK:       fnma.d.s0 f8 = f8, f1, f0
; CHECK:       br.ret.sptk.many b0
  %na = fneg float %a
  %r = fpext float %na to double
  ret double %r
}

define float @test_fptrunc_fneg_f64_to_f32(double %a) nounwind {
; CHECK-LABEL: .proc .test_fptrunc_fneg_f64_to_f32
; CHECK-NOT:   fmerge.ns
; CHECK:       fnma.s.s0 f8 = f8, f1, f0
; CHECK:       br.ret.sptk.many b0
  %na = fneg double %a
  %r = fptrunc double %na to float
  ret float %r
}

define float @test_complex_dot_contract(float %a, float %b, float %c, float %d) nounwind {
; CHECK-LABEL: .proc .test_complex_dot_contract
; CHECK-NOT:   fmerge.ns
; CHECK:       fma.s.s0
; CHECK:       {{fms|fnma}}.s.s0
; CHECK:       br.ret.sptk.many b0
  %nc = fneg float %c
  %p1 = fmul contract float %a, %b
  %p2 = fmul contract float %nc, %d
  %r = fadd contract float %p1, %p2
  ret float %r
}

; ---------------------------------------------------------------------------
; 2. Negative IEEE-754 signed-zero guards (must NOT drop -0.0 without nsz)
; ---------------------------------------------------------------------------

define double @neg_fsub_poszero_strict(double %a) nounwind {
; CHECK-LABEL: .proc .neg_fsub_poszero_strict
; CHECK-NOT:   fmerge.ns
; CHECK:       fms.d.s0 f8 = f0, f1, f8
; CHECK:       br.ret.sptk.many b0
  %r = fsub double 0.000000e+00, %a
  ret double %r
}

define double @neg_fneg_fsub_strict(double %a, double %b) nounwind {
; CHECK-LABEL: .proc .neg_fneg_fsub_strict
; CHECK:       fms.d.s0
; CHECK:       fmerge.ns
; CHECK:       br.ret.sptk.many b0
  %s = fsub double %a, %b
  %r = fneg double %s
  ret double %r
}

define float @neg_fneg_fms_strict(float %a, float %b, float %c) nounwind {
; CHECK-LABEL: .proc .neg_fneg_fms_strict
; CHECK:       fms.s.s0
; CHECK:       fmerge.ns
; CHECK:       br.ret.sptk.many b0
  %nc = fneg float %c
  %m = call float @llvm.fma.f32(float %a, float %b, float %nc)
  %r = fneg float %m
  ret float %r
}

; Multi-use fneg(fmul) / fneg(fpext) must NOT fold to fnma(..., f0) without
; nnan, because IA-64 fnma propagates NaNs without inverting their sign bit
; while LLVM fneg must flip the sign bit relative to the observed inner value.
define void @neg_multiuse_fneg_fmul(double %a, double %b, ptr %out0, ptr %out1) nounwind {
; CHECK-LABEL: .proc .neg_multiuse_fneg_fmul
; CHECK:       fma.d.s0
; CHECK:       fmerge.ns
; CHECK-NOT:   fnma.d.s0
; CHECK:       br.ret.sptk.many b0
  %m = fmul double %a, %b
  %nm = fneg double %m
  store double %m, ptr %out0, align 8
  store double %nm, ptr %out1, align 8
  ret void
}

define void @neg_multiuse_fneg_fpext(float %a, ptr %out0, ptr %out1) nounwind {
; CHECK-LABEL: .proc .neg_multiuse_fneg_fpext
; CHECK:       fma.d.s0
; CHECK:       fmerge.ns
; CHECK-NOT:   fnma.d.s0
; CHECK:       br.ret.sptk.many b0
  %e = fpext float %a to double
  %ne = fneg double %e
  store double %e, ptr %out0, align 8
  store double %ne, ptr %out1, align 8
  ret void
}

; Strict fadd(a, +0.0) and fma(a, -1.0, +0.0) without nsz must NOT coalesce
; hardwired f0 into operand f2 of fma/fnma (which skips fp_add and returns
; -0.0 instead of +0.0 on (-0.0) + (+0.0)).
define double @neg_fadd_poszero_strict(double %a) nounwind {
; CHECK-LABEL: .proc .neg_fadd_poszero_strict
; CHECK:       {{fabs|fmerge\.s}} [[Z:f[1-9][0-9]*]] = f0
; CHECK:       fma.d.s0 f8 = f8, f1, [[Z]]
; CHECK:       br.ret.sptk.many b0
  %r = fadd double %a, 0.000000e+00
  ret double %r
}

define double @neg_fma_poszero_strict(double %a, double %b) nounwind {
; CHECK-LABEL: .proc .neg_fma_poszero_strict
; CHECK:       {{fabs|fmerge\.s}} [[Z:f[1-9][0-9]*]] = f0
; CHECK:       fma.d.s0 f8 = f8, f9, [[Z]]
; CHECK:       br.ret.sptk.many b0
  %r = call double @llvm.fma.f64(double %a, double %b, double 0.000000e+00)
  ret double %r
}

; ---------------------------------------------------------------------------
; 3. Positive aligned paired FP loads (ldfps / ldfpd, M11 non-inc & M12 inc)
; ---------------------------------------------------------------------------

define float @test_ldfps_aligned8(ptr align 8 %p) nounwind {
; CHECK-LABEL: .proc .test_ldfps_aligned8
; CHECK-NOT:   ldfs
; CHECK:       ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v0 = load float, ptr %p, align 8
  %v1 = load float, ptr %p1, align 4
  %s = fadd float %v0, %v1
  ret float %s
}

define float @test_ldfps_postinc8_burst(ptr align 8 %p) nounwind {
; CHECK-LABEL: .proc .test_ldfps_postinc8_burst
; CHECK-NOT:   ldfs
; CHECK:       ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}], 8
; CHECK:       ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %p2 = getelementptr inbounds float, ptr %p, i64 2
  %p3 = getelementptr inbounds float, ptr %p, i64 3
  %v0 = load float, ptr %p, align 8
  %v1 = load float, ptr %p1, align 4
  %v2 = load float, ptr %p2, align 8
  %v3 = load float, ptr %p3, align 4
  %s0 = fadd float %v0, %v1
  %s1 = fadd float %v2, %v3
  %s = fadd float %s0, %s1
  ret float %s
}

define double @test_ldfpd_aligned16(ptr align 16 %p) nounwind {
; CHECK-LABEL: .proc .test_ldfpd_aligned16
; CHECK-NOT:   ldfd
; CHECK:       ldfpd f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds double, ptr %p, i64 1
  %v0 = load double, ptr %p, align 16
  %v1 = load double, ptr %p1, align 8
  %s = fadd double %v0, %v1
  ret double %s
}

define double @test_ldfpd_postinc16_burst(ptr align 16 %p) nounwind {
; CHECK-LABEL: .proc .test_ldfpd_postinc16_burst
; CHECK-NOT:   ldfd
; CHECK:       ldfpd f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}], 16
; CHECK:       ldfpd f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds double, ptr %p, i64 1
  %p2 = getelementptr inbounds double, ptr %p, i64 2
  %p3 = getelementptr inbounds double, ptr %p, i64 3
  %v0 = load double, ptr %p, align 16
  %v1 = load double, ptr %p1, align 8
  %v2 = load double, ptr %p2, align 16
  %v3 = load double, ptr %p3, align 8
  %s0 = fadd double %v0, %v1
  %s1 = fadd double %v2, %v3
  %s = fadd double %s0, %s1
  ret double %s
}

declare void @fill_floats(ptr) nounwind
declare void @fill_doubles(ptr) nounwind

define float @test_ldfps_stack_alloca_upgrade() nounwind {
; CHECK-LABEL: .proc .test_ldfps_stack_alloca_upgrade
; CHECK-NOT:   ldfs
; CHECK:       ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %buf = alloca [4 x float], align 4
  call void @fill_floats(ptr %buf)
  %p1 = getelementptr inbounds float, ptr %buf, i64 1
  %v0 = load float, ptr %buf, align 4
  %v1 = load float, ptr %p1, align 4
  %s = fadd float %v0, %v1
  ret float %s
}

define double @test_ldfpd_stack_alloca_upgrade() nounwind {
; CHECK-LABEL: .proc .test_ldfpd_stack_alloca_upgrade
; CHECK-NOT:   ldfd
; CHECK:       ldfpd f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %buf = alloca [4 x double], align 8
  call void @fill_doubles(ptr %buf)
  %p1 = getelementptr inbounds double, ptr %buf, i64 1
  %v0 = load double, ptr %buf, align 8
  %v1 = load double, ptr %p1, align 8
  %s = fadd double %v0, %v1
  ret double %s
}

; ---------------------------------------------------------------------------
; 4. Negative ldfp safety guards (alignment, volatile, atomic, aliasing store)
; ---------------------------------------------------------------------------

define float @neg_ldfps_align4(ptr align 4 %p) nounwind {
; CHECK-LABEL: .proc .neg_ldfps_align4
; CHECK-NOT:   ldfps
; CHECK:       ldfs
; CHECK:       ldfs
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v0 = load float, ptr %p, align 4
  %v1 = load float, ptr %p1, align 4
  %s = fadd float %v0, %v1
  ret float %s
}

define double @neg_ldfpd_align8(ptr align 8 %p) nounwind {
; CHECK-LABEL: .proc .neg_ldfpd_align8
; CHECK-NOT:   ldfpd
; CHECK:       ldfd
; CHECK:       ldfd
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds double, ptr %p, i64 1
  %v0 = load double, ptr %p, align 8
  %v1 = load double, ptr %p1, align 8
  %s = fadd double %v0, %v1
  ret double %s
}

define float @neg_ldfps_volatile(ptr align 8 %p) nounwind {
; CHECK-LABEL: .proc .neg_ldfps_volatile
; CHECK-NOT:   ldfps
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v0 = load volatile float, ptr %p, align 8
  %v1 = load volatile float, ptr %p1, align 4
  %s = fadd float %v0, %v1
  ret float %s
}

define float @neg_ldfps_atomic(ptr align 8 %p) nounwind {
; CHECK-LABEL: .proc .neg_ldfps_atomic
; CHECK-NOT:   ldfps
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v0 = load atomic float, ptr %p monotonic, align 8
  %v1 = load atomic float, ptr %p1 monotonic, align 4
  %s = fadd float %v0, %v1
  ret float %s
}

define float @neg_ldfps_intervening_store(ptr align 8 %p, ptr %q, float %x) nounwind {
; CHECK-LABEL: .proc .neg_ldfps_intervening_store
; CHECK-NOT:   ldfps
; CHECK:       ldfs
; CHECK:       stfs
; CHECK:       ldfs
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v0 = load float, ptr %p, align 8
  store float %x, ptr %q, align 4
  %v1 = load float, ptr %p1, align 4
  %s = fadd float %v0, %v1
  ret float %s
}

; ---------------------------------------------------------------------------
; 5. Additional ldfp coverage: Hi-before-Lo, predicated IfCvt, loop TailIV
; ---------------------------------------------------------------------------

define float @test_ldfps_hi_before_lo(ptr align 8 %p) nounwind {
; CHECK-LABEL: .proc .test_ldfps_hi_before_lo
; CHECK-NOT:   ldfs
; CHECK:       ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v1 = load float, ptr %p1, align 4
  %v0 = load float, ptr %p, align 8
  %s = fsub float %v1, %v0
  ret float %s
}

define float @test_ldfps_ifcvt_predicated(i1 %cond, ptr %pp) nounwind {
; CHECK-LABEL: .proc .test_ldfps_ifcvt_predicated
; CHECK:       (p{{[1-9][0-9]*}}) ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
entry:
  br i1 %cond, label %then, label %else
then:
  %q = load ptr, ptr %pp, align 8
  %q1 = getelementptr inbounds float, ptr %q, i64 1
  %v0 = load float, ptr %q, align 8
  %v1 = load float, ptr %q1, align 4
  %s = fadd float %v0, %v1
  br label %join
else:
  br label %join
join:
  %res = phi float [ %s, %then ], [ 0.000000e+00, %else ]
  ret float %res
}

define float @test_ldfps_tail_iv(ptr align 8 %p, ptr %out_next) nounwind {
; CHECK-LABEL: .proc .test_ldfps_tail_iv
; CHECK:       ldfps f{{[0-9]*[02468]}}, f{{[0-9]*[13579]}} = [r{{[0-9]+}}], 8
; CHECK:       br.ret.sptk.many b0
entry:
  %p2 = getelementptr inbounds float, ptr %p, i64 2
  %p3 = getelementptr inbounds float, ptr %p, i64 3
  %v0 = load float, ptr %p2, align 8
  %v1 = load float, ptr %p3, align 4
  %pnext = getelementptr inbounds float, ptr %p, i64 4
  br label %done
done:
  store ptr %pnext, ptr %out_next, align 8
  %s = fadd float %v0, %v1
  ret float %s
}
