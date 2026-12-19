; RUN: opt -passes='lower-trapping-eh,dse,early-cse<memssa>,instcombine,dce,function-attrs,verify' -S < %s | FileCheck %s

@g_fp = external global ptr
@g_ip = external global ptr

declare void @virtual_protect(ptr)
declare void @escape_ptr(ptr)
declare void @llvm.memcpy.inline.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memset.inline.p0.i64(ptr, i8, i64, i1)
declare <4 x i32> @llvm.masked.load.v4i32.p0(ptr, i32, <4 x i1>, <4 x i32>)
declare void @llvm.masked.store.v4i32.p0(<4 x i32>, ptr, i32, <4 x i1>)
declare void @llvm.seh.try.begin()
declare void @llvm.localescape(...)
declare ptr @llvm.localrecover(ptr, ptr, i32)
declare double @llvm.floor.f64(double)
declare double @llvm.ceil.f64(double)
declare double @llvm.sin.f64(double)
declare double @llvm.pow.f64(double, double)
declare double @llvm.minnum.f64(double, double)
declare double @llvm.ldexp.f64.i32(double, i32)
declare i64 @llvm.lrint.i64.f64(double)

; 1A: Disjoint TBAA must not allow DSE to kill escaped-alloca writes before a
; trapping load of an unrelated type.
define i32 @disjoint_tbaa_escaped_alloca(ptr %bad_int) "async-exceptions" {
; CHECK-LABEL: define i32 @disjoint_tbaa_escaped_alloca(
; CHECK: store volatile float 4.200000e+01, ptr %local_f
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %bad_int)
; CHECK-NOT: !tbaa
  %local_f = alloca float, align 4
  store float 0.000000e+00, ptr %local_f, align 4, !tbaa !3
  store ptr %local_f, ptr @g_fp, align 8, !tbaa !5
  store float 4.200000e+01, ptr %local_f, align 4, !tbaa !3
  %v = load i32, ptr %bad_int, align 4, !tbaa !7
  ret i32 %v
}

; 1B: Immutable TBAA must not allow EarlyCSE<memssa> to CSE trapping.load
; across an arbitrary call.
define i32 @immutable_tbaa_no_cse(ptr %obj) "async-exceptions" {
; CHECK-LABEL: define i32 @immutable_tbaa_no_cse(
; CHECK: %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %obj)
; CHECK: call void @virtual_protect(ptr %obj)
; CHECK: %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %obj)
  %v1 = load i32, ptr %obj, align 4, !tbaa !0
  call void @virtual_protect(ptr %obj)
  %v2 = load i32, ptr %obj, align 4, !tbaa !0
  %sum = add i32 %v1, %v2
  ret i32 %sum
}

; 2A & 2B: Constrained FP ops in trapping blocks emit @llvm.trapping.barrier()
; so DSE preserves escaped-alloca writes before FP traps and FunctionAttrs
; does not infer nounwind/inaccessiblemem on pure-FP helpers.
define double @escaped_before_fdiv(double %a, double %b) "async-exceptions" {
; CHECK-LABEL: define double @escaped_before_fdiv(
; CHECK: store volatile i32 42, ptr %x
; CHECK: call double @llvm.experimental.constrained.fdiv.f64(double %a, double %b, metadata !"round.dynamic", metadata !"fpexcept.strict")
; CHECK: call void @llvm.trapping.barrier()
  %x = alloca i32, align 4
  store i32 0, ptr %x, align 4
  store ptr %x, ptr @g_ip, align 8
  store i32 42, ptr %x, align 4
  %q = fdiv double %a, %b
  ret double %q
}

define double @pure_fdiv_helper(double %a, double %b) "async-exceptions" {
; CHECK-LABEL: define double @pure_fdiv_helper(
; CHECK-SAME: #[[HELPER_ATTR:[0-9]+]]
; CHECK: call double @llvm.experimental.constrained.fdiv.f64(
; CHECK: call void @llvm.trapping.barrier()
  %q = fdiv double %a, %b
  ret double %q
}

; 2C: EarlyCSE must not CSE trapping loads across an FP trap.
define i32 @no_cse_across_fdiv(ptr %p, double %a, double %b) "async-exceptions" {
; CHECK-LABEL: define i32 @no_cse_across_fdiv(
; CHECK: %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: call double @llvm.experimental.constrained.fdiv.f64(
; CHECK: call void @llvm.trapping.barrier()
; CHECK: %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %v1 = load i32, ptr %p, align 4
  %q = fdiv double %a, %b
  %v2 = load i32, ptr %p, align 4
  %sum = add i32 %v1, %v2
  ret i32 %sum
}

; 5.3: Additional unconstrained FP intrinsics lower to constrained forms.
define double @fp_intrinsics_constrained(double %a, double %b, i32 %e) "async-exceptions" {
; CHECK-LABEL: define double @fp_intrinsics_constrained(
; CHECK: call double @llvm.experimental.constrained.floor.f64(
; CHECK: call double @llvm.experimental.constrained.ceil.f64(
; CHECK: call double @llvm.experimental.constrained.sin.f64(
; CHECK: call double @llvm.experimental.constrained.pow.f64(
; CHECK: call double @llvm.experimental.constrained.minnum.f64(
; CHECK: call double @llvm.experimental.constrained.ldexp.f64.i32(
; CHECK: call i64 @llvm.experimental.constrained.lrint.i64.f64(
; CHECK: call double @llvm.experimental.constrained.sitofp.f64.i64(
; CHECK: call void @llvm.trapping.barrier()
  %v1 = call double @llvm.floor.f64(double %a)
  %v2 = call double @llvm.ceil.f64(double %v1)
  %v3 = call double @llvm.sin.f64(double %v2)
  %v4 = call double @llvm.pow.f64(double %v3, double %b)
  %v5 = call double @llvm.minnum.f64(double %v4, double %a)
  %v6 = call double @llvm.ldexp.f64.i32(double %v5, i32 %e)
  %i = call i64 @llvm.lrint.i64.f64(double %v6)
  %f = sitofp i64 %i to double
  ret double %f
}

; 6: memcpy.inline, memset.inline, va_arg, masked.load, and localrecover OOB.
define void @mem_inline_trapping(ptr %d, ptr %s) "async-exceptions" {
; CHECK-LABEL: define void @mem_inline_trapping(
; CHECK: call void @llvm.trapping.memcpy.p0.p0.i64(ptr align 4 %d, ptr align 4 %s, i64 16)
; CHECK: call void @llvm.trapping.memset.p0.i64(ptr align 4 %d, i8 0, i64 16)
  call void @llvm.memcpy.inline.p0.p0.i64(ptr align 4 %d, ptr align 4 %s, i64 16, i1 false)
  call void @llvm.memset.inline.p0.i64(ptr align 4 %d, i8 0, i64 16, i1 false)
  ret void
}

define i32 @va_arg_and_masked(ptr %ap, ptr %p, <4 x i1> %m) "async-exceptions" {
; CHECK-LABEL: define i32 @va_arg_and_masked(
; CHECK: %a = va_arg ptr %ap, i32
; CHECK: call void @llvm.trapping.barrier()
; CHECK: call <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr align 4 %p, <4 x i1> %m, <4 x i32> zeroinitializer)
  %a = va_arg ptr %ap, i32
  %v = call <4 x i32> @llvm.masked.load.v4i32.p0(ptr %p, i32 4, <4 x i1> %m, <4 x i32> zeroinitializer)
  %e = extractelement <4 x i32> %v, i32 0
  %r = add i32 %a, %e
  ret i32 %r
}

; Volatile and atomic memory ops emit @llvm.trapping.barrier() so DSE preserves
; escaped-alloca writes and PostOrderFunctionAttrs does not infer nounwind.
define i32 @escaped_before_vol(ptr %bad) "async-exceptions" {
; CHECK-LABEL: define {{.*}}i32 @escaped_before_vol(
; CHECK: store volatile i32 42, ptr %x, align 4
; CHECK: store volatile i32 1, ptr %bad, align 4
; CHECK: call void @llvm.trapping.barrier()
  %x = alloca i32, align 4
  store i32 0, ptr %x, align 4
  call void @escape_ptr(ptr %x)
  store i32 42, ptr %x, align 4
  store volatile i32 1, ptr %bad, align 4
  ret i32 0
}

define void @pure_vol_crash(ptr %p) "async-exceptions" {
; CHECK-LABEL: define void @pure_vol_crash(
; CHECK-SAME: #[[VOL_ATTR:[0-9]+]]
; CHECK: store volatile i32 1, ptr %p, align 4
; CHECK: call void @llvm.trapping.barrier()
  store volatile i32 1, ptr %p, align 4
  ret void
}

define i32 @pure_atomic_crash(ptr %p) "async-exceptions" {
; CHECK-LABEL: define i32 @pure_atomic_crash(
; CHECK-SAME: #[[VOL_ATTR]]
; CHECK: atomicrmw volatile add ptr %p, i32 1 seq_cst, align 4
; CHECK: call void @llvm.trapping.barrier()
  %r = atomicrmw add ptr %p, i32 1 seq_cst, align 4
  ret i32 %r
}

; Masked memory ops lower to @llvm.trapping.masked.* so dead loads, all-true
; masks, and read-only writebacks cannot be deleted or downgraded.
define void @dead_masked_load(ptr %p, <4 x i1> %m) "async-exceptions" {
; CHECK-LABEL: define void @dead_masked_load(
; CHECK: call <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr align 4 %p, <4 x i1> %m, <4 x i32> zeroinitializer)
  %v = call <4 x i32> @llvm.masked.load.v4i32.p0(ptr %p, i32 4, <4 x i1> %m, <4 x i32> zeroinitializer)
  ret void
}

define <4 x i32> @const_mask_load(ptr %p) "async-exceptions" {
; CHECK-LABEL: define <4 x i32> @const_mask_load(
; CHECK: call <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr align 4 %p, <4 x i1> splat (i1 true), <4 x i32> zeroinitializer)
; CHECK-NOT: load <4 x i32>
  %v = call <4 x i32> @llvm.masked.load.v4i32.p0(ptr %p, i32 4, <4 x i1> <i1 true, i1 true, i1 true, i1 true>, <4 x i32> zeroinitializer)
  ret <4 x i32> %v
}

define void @readonly_masked_writeback(ptr %p, <4 x i1> %m) "async-exceptions" {
; CHECK-LABEL: define void @readonly_masked_writeback(
; CHECK: %v = call <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr align 4 %p, <4 x i1> %m, <4 x i32> zeroinitializer)
; CHECK: call void @llvm.trapping.masked.store.v4i32.p0(<4 x i32> %v, ptr align 4 %p, <4 x i1> %m)
  %v = call <4 x i32> @llvm.masked.load.v4i32.p0(ptr %p, i32 4, <4 x i1> %m, <4 x i32> zeroinitializer)
  call void @llvm.masked.store.v4i32.p0(<4 x i32> %v, ptr %p, i32 4, <4 x i1> %m)
  ret void
}

; Unbalanced seh.try.begin inside a CFG cycle must terminate cleanly.
define void @cyclic_unbalanced_seh_try(i1 %cond, ptr %p) {
; CHECK-LABEL: define void @cyclic_unbalanced_seh_try(
; CHECK: call void @llvm.seh.try.begin()
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
entry:
  br label %loop

loop:
  call void @llvm.seh.try.begin()
  %v = load i32, ptr %p, align 4
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

define void @parent_localescape() {
  %x = alloca i32, align 4
  call void (...) @llvm.localescape(ptr %x)
  ret void
}

define i32 @child_localrecover_bounds(ptr %fp) "async-exceptions" {
; CHECK-LABEL: define i32 @child_localrecover_bounds(
; CHECK: %ok = load i32, ptr %p, align 4
; CHECK: %oob = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %oob_ptr)
  %p = call ptr @llvm.localrecover(ptr @parent_localescape, ptr %fp, i32 0)
  %ok = load i32, ptr %p, align 4
  %oob_ptr = getelementptr i8, ptr %p, i64 8
  %oob = load i32, ptr %oob_ptr, align 4
  %sum = add i32 %ok, %oob
  ret i32 %sum
}

; CHECK: attributes #[[VOL_ATTR]] = { null_pointer_is_valid "async-exceptions" "trapping-eh" }
; CHECK: attributes #[[HELPER_ATTR]] = { null_pointer_is_valid strictfp "async-exceptions" "trapping-eh" }

!0 = !{!1, !1, i64 0, i64 1}
!1 = !{!"vtable pointer", !2, i64 0}
!2 = !{!"Simple C/C++ TBAA"}
!3 = !{!4, !4, i64 0}
!4 = !{!"float", !2, i64 0}
!5 = !{!6, !6, i64 0}
!6 = !{!"any pointer", !2, i64 0}
!7 = !{!8, !8, i64 0}
!8 = !{!"int", !2, i64 0}
