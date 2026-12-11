; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.o %t.poulson.s

; 1. Post-increment loads & stores in a streaming copy/scale loop.
; CHECK-LABEL: stream_copy_postinc:
; CHECK: ld8 r{{[0-9]+}} = [r{{[0-9]+}}], 8
; CHECK: st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 8
; CHECK: br.ret.sptk.many b0
define void @stream_copy_postinc(ptr noalias %dst, ptr noalias %src, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sp = getelementptr inbounds i64, ptr %src, i64 %i
  %dp = getelementptr inbounds i64, ptr %dst, i64 %i
  %v = load i64, ptr %sp, align 8
  %v1 = add i64 %v, 1
  store i64 %v1, ptr %dp, align 8
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit
exit:
  ret void
}

; 2. 32-bit signed and unsigned comparisons use cmp4.* without redundant sxt4/zxt4.
; CHECK-LABEL: cmp4_signed_lt:
; CHECK-NOT: sxt4
; CHECK: cmp4.lt
; CHECK: br.ret.sptk.many b0
define i64 @cmp4_signed_lt(i32 %a, i32 %b, i64 %x, i64 %y) {
entry:
  %c = icmp slt i32 %a, %b
  %r = select i1 %c, i64 %x, i64 %y
  ret i64 %r
}

; CHECK-LABEL: cmp4_unsigned_lt:
; CHECK-NOT: zxt4
; CHECK: cmp4.ltu
; CHECK: br.ret.sptk.many b0
define i64 @cmp4_unsigned_lt(i32 %a, i32 %b, i64 %x, i64 %y) {
entry:
  %c = icmp ult i32 %a, %b
  %r = select i1 %c, i64 %x, i64 %y
  ret i64 %r
}

; 3. Bit-test (tbit.z) & bitfield extraction/deposit/funnel-shift (extr.u, extr, dep, dep.z, shrp).
; CHECK-LABEL: test_bit_k:
; CHECK: tbit.z p{{[0-9]+}}, p{{[0-9]+}} = r{{[0-9]+}}, 13
; CHECK: br.ret.sptk.many b0
define i64 @test_bit_k(i64 %x, i64 %a, i64 %b) {
entry:
  %m = and i64 %x, 8192
  %c = icmp ne i64 %m, 0
  %r = select i1 %c, i64 %a, i64 %b
  ret i64 %r
}

; CHECK-LABEL: test_sign_bit:
; CHECK: tbit.z p{{[0-9]+}}, p{{[0-9]+}} = r{{[0-9]+}}, 63
; CHECK: br.ret.sptk.many b0
define i64 @test_sign_bit(i64 %x, i64 %a, i64 %b) {
entry:
  %c = icmp slt i64 %x, 0
  %r = select i1 %c, i64 %a, i64 %b
  ret i64 %r
}

; CHECK-LABEL: bitfield_extr_u:
; CHECK: extr.u r{{[0-9]+}} = r{{[0-9]+}}, 5, 11
; CHECK: br.ret.sptk.many b0
define i64 @bitfield_extr_u(i64 %x) {
entry:
  %s = lshr i64 %x, 5
  %m = and i64 %s, 2047
  ret i64 %m
}

; CHECK-LABEL: bitfield_extr_s:
; CHECK: extr r{{[0-9]+}} = r{{[0-9]+}}, 8, 12
; CHECK: br.ret.sptk.many b0
define i64 @bitfield_extr_s(i64 %x) {
entry:
  %l = shl i64 %x, 44
  %r = ashr i64 %l, 52
  ret i64 %r
}

; CHECK-LABEL: bitfield_dep_insert:
; CHECK: dep r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 12, 8
; CHECK: br.ret.sptk.many b0
define i64 @bitfield_dep_insert(i64 %dst, i64 %src) {
entry:
  %clr = and i64 %dst, -1044481
  %m = and i64 %src, 255
  %ins = shl i64 %m, 12
  %res = or i64 %clr, %ins
  ret i64 %res
}

; CHECK-LABEL: bitfield_dep_z:
; CHECK: dep.z r{{[0-9]+}} = r{{[0-9]+}}, 16, 12
; CHECK: br.ret.sptk.many b0
define i64 @bitfield_dep_z(i64 %x) {
entry:
  %m = and i64 %x, 4095
  %r = shl i64 %m, 16
  ret i64 %r
}

; CHECK-LABEL: funnel_shrp:
; CHECK: shrp r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 17
; CHECK: br.ret.sptk.many b0
define i64 @funnel_shrp(i64 %hi, i64 %lo) {
entry:
  %a = lshr i64 %lo, 17
  %b = shl i64 %hi, 47
  %r = or i64 %a, %b
  ret i64 %r
}

; 4. Keep i1 logic in predicate registers (cmp.eq.unc + cmp.eq.or / cmp.ne.and)
;    with zero GR round-trip (no tbit.z converting GR back to PR).
; CHECK-LABEL: pred_logic_or:
; CHECK-NOT: tbit.z
; CHECK: cmp.{{eq|lt}}.unc
; CHECK: cmp.{{eq|lt}}.or
; CHECK: br.ret.sptk.many b0
define i64 @pred_logic_or(i64 %a, i64 %b, i64 %c, i64 %d) {
entry:
  %p1 = icmp eq i64 %a, %b
  %p2 = icmp slt i64 %c, %d
  %por = or i1 %p1, %p2
  %r = zext i1 %por to i64
  ret i64 %r
}

; CHECK-LABEL: pred_logic_and:
; CHECK-NOT: tbit.z
; CHECK: cmp.{{eq|lt}}.unc
; CHECK: cmp.{{eq|ne|ge}}.and
; CHECK: br.ret.sptk.many b0
define i64 @pred_logic_and(i64 %a, i64 %b, i64 %c, i64 %d) {
entry:
  %p1 = icmp eq i64 %a, %b
  %p2 = icmp slt i64 %c, %d
  %pand = and i1 %p1, %p2
  %r = zext i1 %pand to i64
  ret i64 %r
}

; 5. Poulson clz and mpy4 (gated on -mcpu=poulson vs -mcpu=itanium2).
declare i64 @llvm.ctlz.i64(i64, i1)

; CHECK-LABEL: poulson_clz:
; POULSON: clz r{{[0-9]+}} = r{{[0-9]+}}
; POULSON-NOT: setf.sig
; IT2: setf.sig
; IT2: getf.exp
; CHECK: br.ret.sptk.many b0
define i64 @poulson_clz(i64 %x) {
entry:
  %c = call i64 @llvm.ctlz.i64(i64 %x, i1 false)
  ret i64 %c
}

; CHECK-LABEL: poulson_mpy4:
; POULSON: mpy4 r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}
; POULSON-NOT: setf.sig
; IT2: setf.sig
; IT2: {{xma\.l|xmpy\.l}}
; CHECK: br.ret.sptk.many b0
define i64 @poulson_mpy4(i32 %a, i32 %b) {
entry:
  %sa = sext i32 %a to i64
  %sb = sext i32 %b to i64
  %p = mul nsw i64 %sa, %sb
  ret i64 %p
}

; 6. Atomic fetchadd4 / fetchadd8 for valid inc3 immediates (+-1, 4, 8, 16).
; CHECK-LABEL: atomic_fetchadd8_pos8:
; CHECK: fetchadd8.acq r{{[0-9]+}} = [r{{[0-9]+}}], 8
; CHECK: br.ret.sptk.many b0
define i64 @atomic_fetchadd8_pos8(ptr %p) {
entry:
  %old = atomicrmw add ptr %p, i64 8 acquire, align 8
  ret i64 %old
}

; CHECK-LABEL: atomic_fetchadd4_sub4:
; CHECK: fetchadd4.rel r{{[0-9]+}} = [r{{[0-9]+}}], -4
; CHECK: br.ret.sptk.many b0
define i32 @atomic_fetchadd4_sub4(ptr %p) {
entry:
  %old = atomicrmw sub ptr %p, i32 4 release, align 4
  ret i32 %old
}

; 7. Generalized shladd/shift constant-multiply synthesis (*15, *24, *45 without xma.l).
; CHECK-LABEL: mul_const_15:
; CHECK-NOT: xma.l
; CHECK-NOT: xmpy.l
; CHECK: dep.z r{{[0-9]+}} = r{{[0-9]+}}, 4, 60
; CHECK: sub r{{[0-9]+}} =
; CHECK: br.ret.sptk.many b0
define i64 @mul_const_15(i64 %x) {
entry:
  %r = mul i64 %x, 15
  ret i64 %r
}

; CHECK-LABEL: mul_const_24:
; CHECK-NOT: xma.l
; CHECK-NOT: xmpy.l
; CHECK: shladd
; CHECK: br.ret.sptk.many b0
define i64 @mul_const_24(i64 %x) {
entry:
  %r = mul i64 %x, 24
  ret i64 %r
}

; CHECK-LABEL: mul_const_45:
; CHECK-NOT: xma.l
; CHECK-NOT: xmpy.l
; CHECK: shladd
; CHECK: shladd
; CHECK: br.ret.sptk.many b0
define i64 @mul_const_45(i64 %x) {
entry:
  %r = mul i64 %x, 45
  ret i64 %r
}

; 8. MachineCombiner FMA_CHAIN splitting & integer tree-height reassociation (-O2).
declare double @llvm.fma.f64(double, double, double)

; CHECK-LABEL: fma_chain_split:
; CHECK: fma.d.s0 f{{[0-9]+}} = f{{[0-9]+}}, f{{[0-9]+}}, f0
; CHECK: fma.d.s0 f{{[0-9]+}} = f{{[0-9]+}}, f1, f{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define double @fma_chain_split(double %acc, double %a, double %b,
                               double %c, double %d) {
entry:
  %t0 = call reassoc nsz double @llvm.fma.f64(double %a, double %b, double %acc)
  %t1 = call reassoc nsz double @llvm.fma.f64(double %b, double %c, double %t0)
  %t2 = call reassoc nsz double @llvm.fma.f64(double %c, double %d, double %t1)
  %t3 = call reassoc nsz double @llvm.fma.f64(double %d, double %a, double %t2)
  ret double %t3
}

; 9. Hardware fmin / fmax from ordered FP compare-and-select.
; CHECK-LABEL: fp_min_max:
; CHECK: fmin.s0
; CHECK: fmax.s0
; CHECK: br.ret.sptk.many b0
define double @fp_min_max(double %a, double %b, double %c) {
entry:
  %lt = fcmp olt double %a, %b
  %mn = select i1 %lt, double %a, double %b
  %gt = fcmp ogt double %mn, %c
  %mx = select i1 %gt, double %mn, double %c
  ret double %mx
}

; 10. Sibling tail call emits direct br.cond.sptk.many without br.call.
define dso_local i64 @tail_callee(i64 %x, i64 %y) {
entry:
  %s = add i64 %x, %y
  ret i64 %s
}

; CHECK-LABEL: sibling_tail_caller:
; CHECK-NOT: br.call
; CHECK: br.cond.sptk.many tail_callee
define dso_local i64 @sibling_tail_caller(i64 %a, i64 %b) {
entry:
  %a1 = add i64 %a, 1
  %r = tail call i64 @tail_callee(i64 %a1, i64 %b)
  ret i64 %r
}
