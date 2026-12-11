; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.o %t.poulson.s

declare i64 @cold_err(i64)
declare i64 @side_helper(i64)

; 1. HyperblockTailDup: side-entrance cold call feeding a diamond merge block.
; CHECK-LABEL: hyperblock_taildup_diamond:
; CHECK: br.ret.sptk.many b0
; CHECK: br.call.sptk.many b0 = side_helper
define i64 @hyperblock_taildup_diamond(i64 %flag, i64 %sel, i64 %a, i64 %b) {
entry:
  %is_cold = icmp eq i64 %flag, 0
  br i1 %is_cold, label %cold_side, label %hot_head, !prof !0

cold_side:
  %cval = call i64 @side_helper(i64 %a)
  br label %merge

hot_head:
  %cond = icmp eq i64 %sel, 0
  br i1 %cond, label %arm_t, label %arm_f

arm_t:
  %t1 = add i64 %a, 11
  %t2 = xor i64 %t1, %b
  br label %merge

arm_f:
  %f1 = sub i64 %b, 7
  %f2 = or i64 %f1, %a
  br label %merge

merge:
  %m = phi i64 [ %cval, %cold_side ], [ %t2, %arm_t ], [ %f2, %arm_f ]
  %res = add i64 %m, 3
  %res2 = shl i64 %res, 1
  ret i64 %res2
}

; 2. 1-cold-exit diamond IfConversion: true arm has a cold error exit while
;    false arm merges into tail. Both arms predicate into Head with a single
;    combined `.unc` exit check.
; CHECK-LABEL: cold_exit_diamond:
; CHECK: cmp.{{eq|ne}}.unc
; CHECK: br.ret.sptk.many b0
; CHECK: br.call.sptk.many b0 = cold_err
define i64 @cold_exit_diamond(i64 %sel, i64 %a, i64 %b, ptr %out) {
entry:
  %cond = icmp eq i64 %sel, 0
  br i1 %cond, label %arm_t, label %arm_f

arm_t:
  %t1 = add i64 %a, %b
  %bad = icmp eq i64 %t1, 0
  br i1 %bad, label %err, label %tail, !prof !0

arm_f:
  %f1 = sub i64 %a, %b
  %f2 = add i64 %f1, 17
  br label %tail

err:
  %e = call i64 @cold_err(i64 %a)
  ret i64 %e

tail:
  %v = phi i64 [ %t1, %arm_t ], [ %f2, %arm_f ]
  store i64 %v, ptr %out, align 8
  %tv = call i64 @side_helper(i64 %v)
  %retv = add i64 %tv, 1
  ret i64 %retv
}

; 3. Post-IfConversion Predicate Promotion: diamond whose first arm computes
;    into a register overwritten on the complement path can be promoted to
;    unconditional execution before PostMachineScheduler.
; CHECK-LABEL: predicate_promotion_diamond:
; CHECK-NOT: br.cond
; CHECK: br.ret.sptk.many b0
define i64 @predicate_promotion_diamond(i64 %sel, i64 %a, i64 %b, i64 %c) {
entry:
  %cond = icmp ne i64 %sel, 0
  br i1 %cond, label %arm_t, label %arm_f

arm_t:
  %t1 = add i64 %a, %b
  %t2 = xor i64 %t1, %c
  br label %join

arm_f:
  %f1 = sub i64 %a, %b
  %f2 = add i64 %f1, %c
  br label %join

join:
  %res = phi i64 [ %t2, %arm_t ], [ %f2, %arm_f ]
  ret i64 %res
}

; 4. SuperblockHoist: hoist safe ALU and dereferenceable load from a hot
;    single-entry continuation block across a cold side-exit guard branch.
; CHECK-LABEL: superblock_hoist_hot_path:
; CHECK: br.call.sptk.many b0 = cold_err
; CHECK: br.ret.sptk.many b0
define i64 @superblock_hoist_hot_path(i64 %guard, ptr dereferenceable(8) %p, i64 %x, i64 %y) {
entry:
  %fail = icmp eq i64 %guard, 0
  br i1 %fail, label %err, label %hot_cont, !prof !0

hot_cont:
  %v = load i64, ptr %p, align 8
  %s1 = add i64 %x, %y
  %s2 = xor i64 %s1, 13
  %out = add i64 %v, %s2
  ret i64 %out

err:
  %e = call i64 @cold_err(i64 %x)
  ret i64 %e
}

; 5a. IA64ParallelCompares PHI regression test: identical incoming PHI values
;     in Tail and live PHI incoming in ExitBB must update cleanly without
;     leaving stale `%bb.-1` operands.
; CHECK-LABEL: parallel_cmp_phi_same_val:
; CHECK: cmp.{{eq|ne}}.unc
; CHECK: cmp.{{eq|ne}}.{{and|or}}
; CHECK: br.ret.sptk.many b0
define i64 @parallel_cmp_phi_same_val(i64 %a, i64 %b, i64 %c, i64 %d, i64 %k) {
entry:
  %base = add i64 %k, 5
  %c0 = icmp eq i64 %a, %b
  br i1 %c0, label %second, label %tail

second:
  %extra = add i64 %base, 9
  %c1 = icmp eq i64 %c, %d
  br i1 %c1, label %exit_bb, label %tail

exit_bb:
  %ev = phi i64 [ %extra, %second ]
  %r1 = call i64 @side_helper(i64 %ev)
  ret i64 %r1

tail:
  %tv = phi i64 [ %base, %entry ], [ %base, %second ]
  %r2 = call i64 @cold_err(i64 %tv)
  ret i64 %r2
}

; 5b. IA64ParallelCompares PHI regression test: differing incoming PHI values
;     from Head vs CmpBB in Tail must skip collapsing CmpBB and remain
;     MachineVerifier-clean.
; CHECK-LABEL: parallel_cmp_phi_diff_val:
; CHECK: br.ret.sptk.many b0
define i64 @parallel_cmp_phi_diff_val(i64 %a, i64 %b, i64 %c, i64 %d, i64 %k) {
entry:
  %v0 = add i64 %k, 1
  %c0 = icmp eq i64 %a, %b
  br i1 %c0, label %second, label %tail

second:
  %v1 = add i64 %k, 2
  %c1 = icmp eq i64 %c, %d
  br i1 %c1, label %exit_bb, label %tail

exit_bb:
  %r1 = call i64 @side_helper(i64 %v1)
  ret i64 %r1

tail:
  %tv = phi i64 [ %v0, %entry ], [ %v1, %second ]
  %r2 = call i64 @cold_err(i64 %tv)
  ret i64 %r2
}

!0 = !{!"branch_weights", i32 1, i32 99}
