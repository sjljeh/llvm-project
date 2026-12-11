; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,COFF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,COFF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.coff.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.coff.obj %t.coff.s
; RUN: llvm-readobj --unwind %t.coff.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: opt -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -passes=loop-unroll -S < %s | FileCheck %s --check-prefix=UNROLL
; RUN: opt -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -passes=inline -S < %s | FileCheck %s --check-prefix=INLINE

@g_table = external global [64 x i64], align 8
@g_sib = external global [64 x i64], align 8
@g_loop = external global [64 x i64], align 8

declare i64 @ext_call(i64)
declare void @use_buf(ptr)
declare double @llvm.sqrt.f64(double)
declare i32 @__gxx_personality_v0(...)

; 1. Function-wide GOT CSE (Step 2A: dominator CSE across external calls).
; ALL-LABEL: got_cse_across_calls:
; COFF: @ltoff(g_table)
; COFF-NOT: @ltoff(g_table)
; ELF: @ltoffx(g_table)
; ELF-NOT: @ltoffx(g_table)
; ALL: br.ret.sptk.many b0
define i64 @got_cse_across_calls(i64 %cond, i64 %idx) {
entry:
  %p0 = getelementptr inbounds [64 x i64], ptr @g_table, i64 0, i64 %idx
  %v0 = load i64, ptr %p0, align 8
  %c1 = call i64 @ext_call(i64 %v0)
  %cmp = icmp eq i64 %cond, 0
  br i1 %cmp, label %left, label %right

left:
  %p1 = getelementptr inbounds [64 x i64], ptr @g_table, i64 0, i64 %c1
  %v1 = load i64, ptr %p1, align 8
  %c2 = call i64 @ext_call(i64 %v1)
  %p2 = getelementptr inbounds [64 x i64], ptr @g_table, i64 0, i64 %c2
  %v2 = load i64, ptr %p2, align 8
  ret i64 %v2

right:
  %p3 = getelementptr inbounds [64 x i64], ptr @g_table, i64 0, i64 %c1
  %v3 = load i64, ptr %p3, align 8
  %res = add i64 %v3, %v0
  ret i64 %res
}

; 2. Function-wide GOT CSE (Step 2B: sibling-branch NCD hoisting with zero entry load).
; ALL-LABEL: got_cse_sibling_ncd:
; COFF: @ltoff(g_sib)
; COFF-NOT: @ltoff(g_sib)
; ELF: @ltoffx(g_sib)
; ELF-NOT: @ltoffx(g_sib)
; ALL: br.ret.sptk.many b0
define i64 @got_cse_sibling_ncd(i64 %cond, i64 %i, i64 %j) {
entry:
  %cmp = icmp eq i64 %cond, 0
  br i1 %cmp, label %left, label %right

left:
  %c1 = call i64 @ext_call(i64 %i)
  %pl = getelementptr inbounds [64 x i64], ptr @g_sib, i64 0, i64 %c1
  %vl = load i64, ptr %pl, align 8
  ret i64 %vl

right:
  %c2 = call i64 @ext_call(i64 %j)
  %pr = getelementptr inbounds [64 x i64], ptr @g_sib, i64 0, i64 %c2
  %vr = load i64, ptr %pr, align 8
  ret i64 %vr
}

; 3. Function-wide GOT hoisting (Step 1: loop-header GOT load hoisted to preheader).
; ALL-LABEL: got_hoist_loop_preheader:
; COFF: @ltoff(g_loop)
; COFF-NOT: @ltoff(g_loop)
; ELF: @ltoffx(g_loop)
; ELF-NOT: @ltoffx(g_loop)
; ALL: br.ret.sptk.many b0
define i64 @got_hoist_loop_preheader(i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %sum, %loop ]
  %c = call i64 @ext_call(i64 %i)
  %p = getelementptr inbounds [64 x i64], ptr @g_loop, i64 0, i64 %c
  %v = load i64, ptr %p, align 8
  %sum = add i64 %acc, %v
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %out = phi i64 [ 0, %entry ], [ %sum, %loop ]
  ret i64 %out
}

; 4. EH invoke safety for GOT CSE: invoke block must never hoist post-invoke GOT
;    loads across the unwind edge into a catch block.
; ALL-LABEL: got_cse_eh_invoke_safe:
; ALL: br.ret.sptk.many b0
define i64 @got_cse_eh_invoke_safe(i64 %x) personality ptr @__gxx_personality_v0 {
entry:
  %r = invoke i64 @ext_call(i64 %x)
          to label %normal unwind label %lpad

normal:
  %pn = getelementptr inbounds [64 x i64], ptr @g_table, i64 0, i64 %r
  %vn = load i64, ptr %pn, align 8
  ret i64 %vn

lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  br label %catch_body

catch_body:
  %pc = getelementptr inbounds [64 x i64], ptr @g_table, i64 0, i64 %x
  %vc = load i64, ptr %pc, align 8
  ret i64 %vc
}

; 5. Tiny clean-b0 epilogue predication: conditional early return emits
;    predicated br.ret instead of branching to a shared epilogue block.
; ALL-LABEL: tiny_epilogue_pred_ret:
; ALL: (p{{[0-9]+}}) br.ret.sptk.many b0
define i64 @tiny_epilogue_pred_ret(i64 %a, i64 %b, i64 %c) {
entry:
  %z0 = icmp eq i64 %a, 0
  br i1 %z0, label %early, label %mid

mid:
  %z1 = icmp eq i64 %b, 0
  br i1 %z1, label %early, label %work

work:
  %s = add i64 %a, %b
  %t = xor i64 %s, %c
  ret i64 %t

early:
  %e = add i64 %c, 7
  ret i64 %e
}

; 6. Stack-protector FailBB compaction (single-return): failure block forwards
;    the already-loaded cookie register with zero ld8 reload.
; ALL-LABEL: ssp_failbb_compact_single:
; COFF: @gprel(__security_cookie)
; COFF: .copy_state 1
; COFF-NOT: ld8
; COFF: br.call.sptk.many b0 = .__security_check_cookie
; ELF: @ltoffx(__stack_chk_guard)
; ELF: br.call.sptk.many b0 = __stack_chk_fail
define i64 @ssp_failbb_compact_single(i64 %x) sspreq {
entry:
  %buf = alloca [32 x i8], align 16
  call void @use_buf(ptr %buf)
  %r = add i64 %x, 1
  ret i64 %r
}

; 7. Stack-protector FailBB compaction (multi-return shared FailBB via PHI):
;    failure block forwards the cookie register with zero ld8 reload.
; ALL-LABEL: ssp_failbb_compact_multi:
; COFF: @gprel(__security_cookie)
; COFF: .copy_state 1
; COFF-NOT: ld8
; COFF: br.call.sptk.many b0 = .__security_check_cookie
; COFF: .handlerdata
; ELF: @ltoffx(__stack_chk_guard)
; ELF: br.call.sptk.many b0 = __stack_chk_fail
define i64 @ssp_failbb_compact_multi(i64 %x, i64 %c) sspreq {
entry:
  %buf = alloca [64 x i8], align 16
  %cmp = icmp eq i64 %c, 0
  br i1 %cmp, label %early, label %work

early:
  ret i64 0

work:
  call void @use_buf(ptr %buf)
  %v = load i8, ptr %buf, align 1
  %e = zext i8 %v to i64
  %r = add i64 %e, %x
  ret i64 %r
}

; 8. RSE-aware TTI inlining: non-static multi-BB call-containing callee and
;    fdiv-containing callee incur higher call penalties while small leaf helpers
;    continue to inline cleanly.
define internal i64 @small_leaf_helper(i64 %x) {
  %a = add i64 %x, 3
  %b = xor i64 %a, 11
  ret i64 %b
}

define i64 @nonstatic_multibb_caller_callee(i64 %x, i64 %y) {
entry:
  %c = icmp eq i64 %x, 0
  br i1 %c, label %t, label %f

t:
  %r1 = call i64 @ext_call(i64 %y)
  %r2 = call i64 @ext_call(i64 %r1)
  %r3 = add i64 %r2, %y
  ret i64 %r3

f:
  %r4 = call i64 @ext_call(i64 %x)
  %r5 = sub i64 %r4, %y
  ret i64 %r5
}

; INLINE-LABEL: define i64 @rse_inline_caller(
; INLINE-NOT: call i64 @small_leaf_helper
; INLINE: call i64 @nonstatic_multibb_caller_callee
define i64 @rse_inline_caller(i64 %a, i64 %b) {
  %l = call i64 @small_leaf_helper(i64 %a)
  %m = call i64 @nonstatic_multibb_caller_callee(i64 %l, i64 %b)
  ret i64 %m
}

; 9. FP division, fsqrt, and volatile FP load/store loops must not be unrolled.
; UNROLL-LABEL: define double @no_unroll_fdiv_loop(
; UNROLL: fdiv double
; UNROLL-NOT: fdiv double
define double @no_unroll_fdiv_loop(ptr %p, i64 %n, double %init) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi double [ %init, %entry ], [ %q, %loop ]
  %gep = getelementptr inbounds double, ptr %p, i64 %i
  %v = load double, ptr %gep, align 8
  %q = fdiv double %acc, %v
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %out = phi double [ %init, %entry ], [ %q, %loop ]
  ret double %out
}

; UNROLL-LABEL: define double @no_unroll_volatile_fp_load_loop(
; UNROLL: load volatile double
; UNROLL-NOT: load volatile double
define double @no_unroll_volatile_fp_load_loop(ptr %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %sum, %loop ]
  %gep = getelementptr inbounds double, ptr %p, i64 %i
  %v = load volatile double, ptr %gep, align 8
  %sum = fadd double %acc, %v
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %out = phi double [ 0.0, %entry ], [ %sum, %loop ]
  ret double %out
}

; UNROLL-LABEL: define void @no_unroll_volatile_fp_store_loop(
; UNROLL: store volatile double
; UNROLL-NOT: store volatile double
define void @no_unroll_volatile_fp_store_loop(ptr %p, i64 %n, double %v) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %gep = getelementptr inbounds double, ptr %p, i64 %i
  store volatile double %v, ptr %gep, align 8
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

; UNROLL-LABEL: define double @no_unroll_fsqrt_loop(
; UNROLL: call double @llvm.sqrt.f64
; UNROLL-NOT: call double @llvm.sqrt.f64
define double @no_unroll_fsqrt_loop(ptr %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %sum, %loop ]
  %gep = getelementptr inbounds double, ptr %p, i64 %i
  %v = load double, ptr %gep, align 8
  %s = call double @llvm.sqrt.f64(double %v)
  %sum = fadd double %acc, %s
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %out = phi double [ 0.0, %entry ], [ %sum, %loop ]
  ret double %out
}

; UNWIND: UnwindInformation [
; UNWIND: RuntimeFunction {
; UNWIND: Version: 3
; UNWIND: B1: label_state(label=1)
; UNWIND: B1: copy_state(label=1)
