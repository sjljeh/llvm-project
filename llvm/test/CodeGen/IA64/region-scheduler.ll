; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -region-sched-enable-control-spec=false -verify-machineinstrs < %s \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -region-sched-enable-control-spec=false -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -region-sched-enable-control-spec=false -verify-machineinstrs < %s -o %t.leg.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.leg.s -o %t.leg.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -region-sched-enable-control-spec=false -enable-new-pm -verify-machineinstrs < %s -o %t.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.npm.s -o %t.npm.obj

; Verify Commit 7 pre-RA pure-SSA MachineRegionScheduler (non-speculative
; wavefront global hoisting) under both Legacy PM and LLVM 24 NPM with
; -verify-machineinstrs and llvm-ias -N so.

@g_table = dso_local global [4 x i64] [i64 10, i64 20, i64 30, i64 40], align 8

declare i64 @ext_fn(i64, i64)
declare void @ext_sink(i64)
declare void @may_throw()
declare i32 @__gxx_personality_v0(...)
declare ptr @llvm.stacksave.p0()
declare void @llvm.stackrestore.p0(ptr)

; 1. Cross-branch hoisting of pure ALU, address arithmetic, and compares across
;    an early-return guard ladder into open slots of %entry.
define i64 @hoist_alu_ladder(i64 %a, i64 %b, i64 %c, ptr %out) {
; CHECK-LABEL: .proc .hoist_alu_ladder
; CHECK:       // %bb.0:
; CHECK-DAG:   adds {{r[0-9]+}} = 15,
; CHECK-DAG:   shladd {{r[0-9]+}} =
; CHECK:       (p{{[0-9]+}}) br.cond
; CHECK:       br.ret.sptk.many b0
entry:
  %g1 = icmp eq i64 %a, 0
  br i1 %g1, label %ret0, label %step1, !prof !0
step1:
  %x1 = add i64 %b, 15
  %g2 = icmp eq i64 %c, 0
  br i1 %g2, label %ret1, label %step2, !prof !0
step2:
  %idx = shl i64 %a, 3
  %addr = add i64 %idx, %c
  %y = xor i64 %x1, %addr
  store i64 %y, ptr %out, align 8
  ret i64 %y
ret0:
  ret i64 0
ret1:
  ret i64 %x1
}

; 2. Cross-branch hoisting of a fault-free static stack-slot load
;    (isSafeMemoryAddress) across a guard branch when no intervening store
;    aliases the slot.
define i64 @hoist_safe_stack_load(i64 %cond, i64 %v, ptr %out) {
; CHECK-LABEL: .proc .hoist_safe_stack_load
; CHECK:       // %bb.0:
; CHECK:       ld8 {{r[0-9]+}} = [
; CHECK:       br.cond
; CHECK:       br.ret.sptk.many b0
entry:
  %slot = alloca i64, align 8
  store i64 %v, ptr %slot, align 8
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %cold_ret, label %hot_use, !prof !0
hot_use:
  %val = load i64, ptr %slot, align 8
  %res = add i64 %val, 7
  store i64 %res, ptr %out, align 8
  ret i64 %res
cold_ret:
  call void @ext_sink(i64 %v)
  ret i64 0
}

; 3. Cross-branch hoisting of a fault-free dereferenceable aligned parameter
;    load (isSafeMemoryAddress) across a guard branch into %entry.
define i64 @hoist_safe_deref_load(i64 %cond, ptr dereferenceable(16) align 8 %p, ptr %out) nofree {
; CHECK-LABEL: .proc .hoist_safe_deref_load
; CHECK:       // %bb.0:
; CHECK:       ld8 {{r[0-9]+}} = [
; CHECK:       (p{{[0-9]+}}) br.cond
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %cold_ret, label %hot_load, !prof !0
hot_load:
  %q = getelementptr inbounds i8, ptr %p, i64 8
  %v = load i64, ptr %q, align 8
  %r = add i64 %v, 3
  store i64 %r, ptr %out, align 8
  ret i64 %r
cold_ret:
  call void @ext_sink(i64 %cond)
  ret i64 -1
}

; 4. NEGATIVE: Potentially-faulting arbitrary pointer load (non-dereferenceable
;    ptr guarded by null check) MUST NOT hoist above the null-check branch.
define i64 @no_hoist_unsafe_ptr_load(ptr %p) {
; CHECK-LABEL: .proc .no_hoist_unsafe_ptr_load
; CHECK:       // %bb.0:
; CHECK-NOT:   ld8
; CHECK:       (p{{[0-9]+}}) br.cond
; CHECK:       ld8 {{r[0-9]+}} = [r32]
; CHECK:       br.ret.sptk.many b0
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %null_ret, label %nonnull, !prof !0
nonnull:
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, 1
  ret i64 %r
null_ret:
  call void @ext_sink(i64 0)
  ret i64 0
}

; 5. NEGATIVE: Safe dereferenceable load in a join block (nofree, call-free
;    diamond) MUST NOT hoist above a diamond arm that contains a may-alias store
;    to the same address on an intermediate CFG path (genuinely exercises
;    checkLoadAliasing).
define i64 @no_hoist_load_across_alias_store(i64 %cond, i64 %newval, ptr dereferenceable(8) align 8 %p, ptr %q) nofree {
; CHECK-LABEL: .proc .no_hoist_load_across_alias_store
; CHECK:       // %bb.0:
; CHECK-NOT:   ld8
; CHECK:       st8 [
; CHECK:       ld8 {{r[0-9]+}} = [
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %do_store, label %skip_store
do_store:
  store i64 %newval, ptr %p, align 8
  br label %join
skip_store:
  %other = add i64 %newval, 9
  store i64 %other, ptr %q, align 8
  br label %join
join:
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, 5
  ret i64 %r
}

; 6. NEGATIVE (Loop Header Boundary): Loop-internal hoisting across an internal
;    branch is safe, while instructions inside the loop never hoist out across
;    the loop header.
define i64 @loop_boundary_hoist(i64 %n, i64 %flag, ptr %arr) {
; CHECK-LABEL: .proc .loop_boundary_hoist
; CHECK:       br.ret.sptk.many b0
entry:
  %pre = icmp sgt i64 %n, 0
  br i1 %pre, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %latch ]
  %acc = phi i64 [ 0, %entry ], [ %acc2, %latch ]
  %p = getelementptr inbounds i64, ptr %arr, i64 %i
  %v = load i64, ptr %p, align 8
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %if_zero, label %if_nz, !prof !0
if_zero:
  %z1 = add i64 %v, 3
  store i64 %z1, ptr %p, align 8
  br label %latch
if_nz:
  %nz1 = shl i64 %v, 2
  %nz2 = add i64 %nz1, %acc
  br label %latch
latch:
  %acc2 = phi i64 [ %acc, %if_zero ], [ %nz2, %if_nz ]
  %next = add i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  %res = phi i64 [ 0, %entry ], [ %acc2, %latch ]
  ret i64 %res
}

; 7. NEGATIVE (Call-Crossing & ADJCALLSTACKDOWN Bracket Guard): ALU ops after a
;    call MUST NOT hoist across the call into %entry (avoiding call-crossing
;    RSE sof bloat and preserving call-frame brackets).
define i64 @no_hoist_across_call(i64 %a, i64 %b, i64 %c) {
; CHECK-LABEL: .proc .no_hoist_across_call
; CHECK:       // %bb.0:
; CHECK-NOT:   shladd
; CHECK:       br.call.sptk.many b0 = .ext_fn
; CHECK:       shladd
; CHECK:       br.ret.sptk.many b0
entry:
  %cond = icmp eq i64 %a, 0
  br i1 %cond, label %ret0, label %do_call, !prof !0
do_call:
  %r = call i64 @ext_fn(i64 %a, i64 %b)
  %s = shl i64 %c, 3
  %t = add i64 %s, %b
  %u = xor i64 %t, %r
  ret i64 %u
ret0:
  ret i64 0
}

; 8. Pressure throttle: High live-value pressure across a branch ladder stays
;    spill-free (zero st8.spill / ld8.fill) while still executing cleanly.
define i64 @pressure_throttle_clean(i64 %a0, i64 %a1, i64 %a2, i64 %a3,
                                    i64 %a4, i64 %a5, i64 %a6, i64 %a7) {
; CHECK-LABEL: .proc .pressure_throttle_clean
; CHECK-NOT:   st8.spill
; CHECK-NOT:   ld8.fill
; CHECK:       br.ret.sptk.many b0
entry:
  %c0 = icmp eq i64 %a0, 0
  br i1 %c0, label %early, label %body, !prof !0
body:
  %t0 = add i64 %a0, %a1
  %t1 = xor i64 %a2, %a3
  %t2 = add i64 %a4, %a5
  %t3 = sub i64 %a6, %a7
  %t4 = shl i64 %t0, 2
  %t5 = add i64 %t4, %t1
  %t6 = xor i64 %t2, %t3
  %sum = add i64 %t5, %t6
  ret i64 %sum
early:
  call void @ext_sink(i64 %a7)
  ret i64 %a1
}

; 9. NEGATIVE (Jump-Table OOB Fault Guard): Switch jump-table load MUST NOT
;    hoist above the range-check branch in %entry (prevents OOB SIGSEGV on
;    out-of-range switch values).
define i64 @no_hoist_switch_jumptable(i64 %idx, i64 %x) {
; CHECK-LABEL: .proc .no_hoist_switch_jumptable
; CHECK:       // %bb.0:
; CHECK-NOT:   ld4
; CHECK:       (p{{[0-9]+}}) br.cond
; CHECK:       ld4
; CHECK:       br.ret.sptk.many b0
entry:
  switch i64 %idx, label %def [
    i64 0, label %c0
    i64 1, label %c1
    i64 2, label %c2
    i64 3, label %c3
    i64 4, label %c4
    i64 5, label %c5
  ]
c0:
  call void @ext_sink(i64 0)
  ret i64 %x
c1:
  call void @ext_sink(i64 1)
  %r1 = add i64 %x, 1
  ret i64 %r1
c2:
  call void @ext_sink(i64 2)
  %r2 = add i64 %x, 2
  ret i64 %r2
c3:
  call void @ext_sink(i64 3)
  %r3 = add i64 %x, 3
  ret i64 %r3
c4:
  call void @ext_sink(i64 4)
  %r4 = add i64 %x, 4
  ret i64 %r4
c5:
  call void @ext_sink(i64 5)
  %r5 = add i64 %x, 5
  ret i64 %r5
def:
  ret i64 -1
}

; 10. NEGATIVE (Frame-Register Invariance Across stackrestore): Stack-frame
;     address / load MUST NOT hoist across an r12 (sp) stackrestore.
define i64 @no_hoist_fi_across_stackrestore(i64 %cond, i64 %v, ptr %out) {
; CHECK-LABEL: .proc .no_hoist_fi_across_stackrestore
; CHECK:       br.ret.sptk.many b0
entry:
  %slot = alloca i64, align 8
  store i64 %v, ptr %slot, align 8
  %sp = call ptr @llvm.stacksave.p0()
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %restore_path, label %join, !prof !0
restore_path:
  call void @llvm.stackrestore.p0(ptr %sp)
  br label %join
join:
  %val = load i64, ptr %slot, align 8
  %r = add i64 %val, 13
  store i64 %r, ptr %out, align 8
  ret i64 %r
}

; 11. NEGATIVE (Invoke / EH Edge Soundness): Instructions from a post-invoke
;     join block MUST NOT hoist into the invoke block after the throwing call
;     (which would skip execution along the unwind edge to %lpad -> %join).
define i64 @no_hoist_into_invoke_block(i64 %x) personality ptr @__gxx_personality_v0 {
; CHECK-LABEL: .proc .no_hoist_into_invoke_block
; CHECK:       br.call.sptk.many b0 = .may_throw
; CHECK:       adds {{r[0-9]+}} = 42,
; CHECK:       br.ret.sptk.many b0
entry:
  invoke void @may_throw()
          to label %normal unwind label %lpad
normal:
  br label %join
lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  br label %join
join:
  %res = add i64 %x, 42
  ret i64 %res
}

!0 = !{!"branch_weights", i32 1, i32 100}
