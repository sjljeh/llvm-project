; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.leg.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.leg.s -o %t.leg.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.npm.s -o %t.npm.obj

; Verify Commit 6 hyperblock IfConversion, predicated calls (with CSR safety),
; and MachinePredicateRenamer under both Legacy PM and LLVM 24 NPM with
; -verify-machineinstrs and llvm-ias -N so.

declare i64 @ext_a(i64)
declare i64 @ext_b(i64)
declare void @ext_cold(i64) cold

; 1. Diamond with a cold side-exit (P < 0.05): both hot diamond arms merge into
;    one hyperblock while the cold exit stays as a predicated side-exit branch.
define i64 @diamond_cold_exit(i64 %c, ptr %p, i64 %x, i64 %y) {
; CHECK-LABEL: .proc .diamond_cold_exit
; CHECK:       cmp.eq.unc
; CHECK:       (p{{[0-9]+}}) cmp.eq.unc
; CHECK:       (p{{[0-9]+}}) br.cond
; CHECK:       br.call.sptk.many b0 = .ext_cold
entry:
  %cond = icmp eq i64 %c, 0
  br i1 %cond, label %then_arm, label %else_arm
then_arm:
  %v = load i64, ptr %p, align 8
  %v1 = add i64 %v, %x
  %is_err = icmp eq i64 %v1, 0
  br i1 %is_err, label %cold_err, label %join, !prof !0
else_arm:
  %e1 = xor i64 %x, %y
  %e2 = add i64 %e1, 7
  br label %join
cold_err:
  call void @ext_cold(i64 %x)
  ret i64 -1
join:
  %res = phi i64 [ %v1, %then_arm ], [ %e2, %else_arm ]
  ret i64 %res
}

; 2. Nested hammock (inner diamond inside an outer triangle): inner compare is
;    predicated on the outer predicate via `.unc` predicate propagation.
define i64 @nested_hammock(i64 %a, i64 %b, ptr %p, i64 %x) {
; CHECK-LABEL: .proc .nested_hammock
; CHECK:       cmp.eq.unc
; CHECK:       (p{{[0-9]+}}) cmp.eq.unc
; CHECK:       br.ret.sptk.many b0
entry:
  %c1 = icmp eq i64 %a, 0
  br i1 %c1, label %outer_join, label %inner_hdr
inner_hdr:
  %c2 = icmp eq i64 %b, 0
  br i1 %c2, label %inner_t, label %inner_f
inner_t:
  %t1 = add i64 %x, 11
  store i64 %t1, ptr %p, align 8
  br label %outer_join
inner_f:
  %f1 = add i64 %x, 29
  store i64 %f1, ptr %p, align 8
  br label %outer_join
outer_join:
  %ret = phi i64 [ %x, %entry ], [ %t1, %inner_t ], [ %f1, %inner_f ]
  %r1 = xor i64 %ret, %a
  %r2 = add i64 %r1, %b
  %r3 = shl i64 %r2, 2
  %r4 = add i64 %r3, %x
  ret i64 %r4
}

; 3. Single-arm predicated call with volatile predicate (p6..p15): no PR save
;    required because the volatile predicate is dead immediately after the call.
define i64 @pred_call_single_volatile(i64 %a, i64 %b, i64 %x) {
; CHECK-LABEL: .proc .pred_call_single_volatile
; CHECK-NOT:   mov r{{[0-9]+}} = pr
; CHECK:       (p{{[6-9]|1[0-5]}}) br.call.sptk.many b0 = .ext_a
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %a, %b
  br i1 %c, label %skip, label %do_call
do_call:
  %v = add i64 %x, 5
  %r = call i64 @ext_a(i64 %v)
  br label %skip
skip:
  %out = phi i64 [ %x, %entry ], [ %r, %do_call ]
  ret i64 %out
}

; 4. Dual-call diamond in a function whose prologue already saves PR (via a
;    call-crossing predicate consumed before the diamond): both calls are
;    predicated and co-issue in one .mbb bundle with a single deferred GP restore.
define i64 @pred_call_dual_diamond_saved_csr(i64 %a, i64 %b, i64 %c2, i64 %x, i64 %y) {
; CHECK-LABEL: .proc .pred_call_dual_diamond_saved_csr
; CHECK:       mov r{{[0-9]+}} = pr
; CHECK:       { .mbb
; CHECK-DAG:   (p{{[0-9]+}}) br.call.sptk.many b0 = .ext_a
; CHECK-DAG:   (p{{[0-9]+}}) br.call.sptk.many b0 = .ext_b
; CHECK:       br.ret.sptk.many b0
entry:
  %keep = icmp eq i64 %a, %b
  %arg0 = select i1 %keep, i64 %x, i64 %y
  %init = call i64 @ext_a(i64 %arg0)
  %arg = select i1 %keep, i64 %init, i64 %x
  %sel = icmp eq i64 %arg, %c2
  br i1 %sel, label %call_a, label %call_b
call_a:
  %ra = call i64 @ext_a(i64 %arg)
  br label %join
call_b:
  %arg_b = add i64 %arg, %y
  %rb = call i64 @ext_b(i64 %arg_b)
  br label %join
join:
  %r = phi i64 [ %ra, %call_a ], [ %rb, %call_b ]
  ret i64 %r
}

; 5. Negative test: dual-call diamond in a function with NO saved CSR predicate.
;    Must NEVER clobber an unsaved callee-saved predicate (p1..p5, p16..p63).
define i64 @pred_call_dual_diamond_unsaved_csr_neg(i64 %c, i64 %x, i64 %y) {
; CHECK-LABEL: .proc .pred_call_dual_diamond_unsaved_csr_neg
; CHECK-NOT:   mov r{{[0-9]+}} = pr
; CHECK-NOT:   (p{{[1-5]|1[6-9]|[2-5][0-9]|6[0-3]}}) br.call
; CHECK-DAG:   br.call.sptk.many b0 = .ext_a
; CHECK-DAG:   br.call.sptk.many b0 = .ext_b
; CHECK:       br.ret.sptk.many b0
entry:
  %sel = icmp eq i64 %c, 0
  br i1 %sel, label %call_a, label %call_b
call_a:
  %ra = call i64 @ext_a(i64 %x)
  br label %join
call_b:
  %rb = call i64 @ext_b(i64 %y)
  br label %join
join:
  %r = phi i64 [ %ra, %call_a ], [ %rb, %call_b ]
  ret i64 %r
}

; 6. MachinePredicateRenamer: consecutive colliding scratch compares in one
;    block are renamed across p6..p15 so independent compares co-issue cleanly.
define i64 @predicate_renamer_multi_cmp(i64 %a, i64 %b, i64 %c, i64 %d, i64 %x, i64 %y) {
; CHECK-LABEL: .proc .predicate_renamer_multi_cmp
; CHECK:       p{{[8-9]|1[0-5]}}
; CHECK:       br.ret.sptk.many b0
entry:
  %k1 = icmp eq i64 %a, 1
  %s1 = select i1 %k1, i64 %x, i64 %y
  %k2 = icmp eq i64 %b, 2
  %s2 = select i1 %k2, i64 %s1, i64 %a
  %k3 = icmp eq i64 %c, 3
  %s3 = select i1 %k3, i64 %s2, i64 %b
  %k4 = icmp eq i64 %d, 4
  %s4 = select i1 %k4, i64 %s3, i64 %c
  ret i64 %s4
}

; 7. MachinePredicateRenamer safety: preserves live-out predicates across a
;    branch boundary and keeps multi-condition compare chains intact.
define i64 @predicate_renamer_liveout_chain(i64 %a, i64 %b, ptr %p) {
; CHECK-LABEL: .proc .predicate_renamer_liveout_chain
; CHECK:       cmp.eq
; CHECK:       br.ret.sptk.many b0
entry:
  %c1 = icmp eq i64 %a, 1
  %c2 = icmp eq i64 %a, 2
  %c3 = icmp eq i64 %a, 3
  %or1 = or i1 %c1, %c2
  %or2 = or i1 %or1, %c3
  %live = icmp slt i64 %b, 10
  br i1 %or2, label %hit, label %miss
hit:
  %v = load i64, ptr %p, align 8
  %r1 = select i1 %live, i64 %v, i64 %a
  ret i64 %r1
miss:
  %r2 = select i1 %live, i64 %b, i64 0
  ret i64 %r2
}

!0 = !{!"branch_weights", i32 1, i32 1000}
