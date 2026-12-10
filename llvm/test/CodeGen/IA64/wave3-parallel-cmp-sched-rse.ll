; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.o %t.poulson.s

declare i64 @external_call(i64)
declare i64 @other_call(i64)

; 1. Pillar 3A: SSA Parallel Compares (`&&` short-circuit diamond lowered to
;    `cmp.*.unc` + parallel `cmp.*.and`/`cmp.*.or` with a single branch).
; CHECK-LABEL: parallel_cmp_and:
; CHECK: cmp.{{eq|ne}}.unc
; CHECK: cmp.{{eq|ne}}.{{and|or}}
; CHECK: (p{{[0-9]+}}) br.cond
; CHECK-NOT: (p{{[0-9]+}}) br.cond
; CHECK: br.ret.sptk.many b0
define i64 @parallel_cmp_and(i64 %a, i64 %b, i64 %c, i64 %d) {
entry:
  %c0 = icmp eq i64 %a, %b
  br i1 %c0, label %second, label %done
second:
  %c1 = icmp eq i64 %c, %d
  br i1 %c1, label %taken, label %done
taken:
  %r = call i64 @external_call(i64 %a)
  ret i64 %r
done:
  %r2 = call i64 @other_call(i64 %b)
  ret i64 %r2
}

; 2. Pillar 3A: SSA Parallel Compares (`||` short-circuit diamond).
; CHECK-LABEL: parallel_cmp_or:
; CHECK: cmp.{{eq|ne}}.unc
; CHECK: cmp.{{eq|ne}}.{{and|or}}
; CHECK: (p{{[0-9]+}}) br.cond
; CHECK-NOT: (p{{[0-9]+}}) br.cond
; CHECK: br.ret.sptk.many b0
define i64 @parallel_cmp_or(i64 %a, i64 %b, i64 %c, i64 %d) {
entry:
  %c0 = icmp eq i64 %a, %b
  br i1 %c0, label %taken, label %second
second:
  %c1 = icmp eq i64 %c, %d
  br i1 %c1, label %taken, label %done
taken:
  %r = call i64 @external_call(i64 %a)
  ret i64 %r
done:
  %r2 = call i64 @other_call(i64 %b)
  ret i64 %r2
}

; 3. Pillar 3A: Format A7 zero-compare parallel `&&` (`a > 0 && b > 0`).
; CHECK-LABEL: parallel_cmp_zero_and:
; CHECK: cmp.{{gt|le|lt|ge}}
; CHECK: cmp.{{gt|le|lt|ge}}.{{and|or|unc}}
; CHECK: (p{{[0-9]+}}) br.cond
; CHECK-NOT: (p{{[0-9]+}}) br.cond
; CHECK: br.ret.sptk.many b0
define i64 @parallel_cmp_zero_and(i64 %a, i64 %b) {
entry:
  %c0 = icmp sgt i64 %a, 0
  br i1 %c0, label %second, label %done
second:
  %c1 = icmp sgt i64 %b, 0
  br i1 %c1, label %taken, label %done
taken:
  %r = call i64 @external_call(i64 %a)
  ret i64 %r
done:
  %r2 = call i64 @other_call(i64 %b)
  ret i64 %r2
}

; 4. Pillar 3B: Probability-aware IfConverter predicates an unpredictable
;    50/50 diamond completely without conditional branches.
; CHECK-LABEL: ifcvt_unpredictable_diamond:
; CHECK-NOT: br.cond
; CHECK: br.ret.sptk.many b0
define i64 @ifcvt_unpredictable_diamond(i64 %cond, i64 %a, i64 %b) {
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %then, label %else, !prof !0
then:
  %t0 = add i64 %a, 7
  %t1 = xor i64 %t0, %b
  %t2 = add i64 %t1, %a
  br label %join
else:
  %e0 = sub i64 %b, 3
  %e1 = or i64 %e0, %a
  %e2 = sub i64 %e1, %b
  br label %join
join:
  %res = phi i64 [ %t2, %then ], [ %e2, %else ]
  ret i64 %res
}

; 5. Pillar 3B: Heavily biased 999:1 cold block with multiple ops stays
;    branched rather than bloating the hot path via if-conversion.
; CHECK-LABEL: ifcvt_cold_biased_kept_branched:
; CHECK: {{(\(p[0-9]+\) br\.ret|br\.cond)}}
; CHECK: st8
; CHECK: br.ret.sptk.many b0
define i64 @ifcvt_cold_biased_kept_branched(i64 %cond, i64 %a, i64 %b, ptr %p) {
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %hot, label %cold, !prof !1
cold:
  %v0 = add i64 %a, 11
  %v1 = xor i64 %v0, %b
  %v2 = shl i64 %v1, 2
  %v3 = add i64 %v2, %a
  store i64 %v3, ptr %p, align 8
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  store i64 %v1, ptr %p1, align 8
  %v4 = add i64 %v3, %b
  br label %hot
hot:
  %res = phi i64 [ %a, %entry ], [ %v4, %cold ]
  ret i64 %res
}

; 6. Pillar 3B: Nested branch completely if-converted using predicated leaf
;    return + dual-predicate inner diamond (zero conditional branches).
; CHECK-LABEL: ifcvt_nested_unc_compare:
; CHECK-NOT: br.cond
; CHECK: (p{{[0-9]+}}) br.ret.sptk.many b0
; CHECK: cmp.lt p{{[0-9]+}}, p{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i64 @ifcvt_nested_unc_compare(i64 %x, i64 %y, i64 %z, i64 %a, i64 %b, ptr %out) {
entry:
  %c0 = icmp ne i64 %x, 0
  br i1 %c0, label %outer_then, label %join, !prof !0
outer_then:
  %c1 = icmp slt i64 %y, %z
  br i1 %c1, label %inner_then, label %inner_else, !prof !0
inner_then:
  %t1 = add i64 %a, %b
  %t2 = xor i64 %t1, %y
  br label %join
inner_else:
  %e1 = sub i64 %a, %b
  %e2 = or i64 %e1, %z
  br label %join
join:
  %res = phi i64 [ %a, %entry ], [ %t2, %inner_then ], [ %e2, %inner_else ]
  store i64 %res, ptr %out, align 8
  %final = add i64 %res, 1
  ret i64 %final
}

; 7. Pillar 3C: Load clustering & Post-RA memory-hazard avoidance across
;    Itanium 2 and Poulson (independent loads clustered, store-to-aliasing-load
;    safely separated).
; CHECK-LABEL: load_cluster_and_hazard:
; CHECK: ld8
; CHECK: ld8
; CHECK: ld8
; CHECK: ld8
; CHECK: st8
; CHECK: br.ret.sptk.many b0
define i64 @load_cluster_and_hazard(ptr %p, ptr %q, i64 %v) {
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %l0 = load i64, ptr %p, align 8
  %l1 = load i64, ptr %p1, align 8
  %l2 = load i64, ptr %p2, align 8
  %l3 = load i64, ptr %p3, align 8
  store i64 %v, ptr %q, align 8
  %p4 = getelementptr inbounds i64, ptr %p, i64 4
  %l4 = load i64, ptr %p4, align 8
  %s0 = add i64 %l0, %l1
  %s1 = add i64 %l2, %l3
  %s2 = add i64 %s0, %s1
  %s3 = add i64 %s2, %l4
  ret i64 %s3
}

; 8. Pillar 3D: Shrink-wrapping skips `alloc` and frame setup on early-exit
;    fast path while preserving valid SCRA unwind directives.
; CHECK-LABEL: shrink_wrap_fast_exit:
; CHECK: .prologue
; CHECK: .body
; CHECK-NOT: alloc
; CHECK: br.ret.sptk.many b0
; CHECK: alloc
; CHECK: br.call.sptk.many b0 = external_call
define i64 @shrink_wrap_fast_exit(i64 %x, i64 %y) {
entry:
  %fast = icmp eq i64 %x, 0
  br i1 %fast, label %fast_exit, label %slow, !prof !1
fast_exit:
  %r0 = add i64 %y, 1
  ret i64 %r0
slow:
  %r1 = call i64 @external_call(i64 %x)
  %r2 = add i64 %r1, %y
  ret i64 %r2
}

; 9. Pillar 3D: Post-increment CSR spill/fill chains (`st8.spill`/`stf.spill`
;    and `ldf.fill`/`ld8.fill` with imm9 post-inc; epilogue restores in reverse
;    CSI order) and valid `.savepsp` unwind directives.
; CHECK-LABEL: csr_postinc_spill_fill:
; CHECK: .savepsp
; CHECK: st8.spill [r{{[0-9]+}}] = r{{[0-9]+}},
; CHECK: stf.spill [r{{[0-9]+}}] = f{{[0-9]+}},
; CHECK: ldf.fill f{{[0-9]+}} = [r{{[0-9]+}}],
; CHECK: ld8.fill r{{[0-9]+}} = [r{{[0-9]+}}],
; CHECK: mov.ret.sptk b0 = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i64 @csr_postinc_spill_fill(i64 %a, i64 %b) {
entry:
  call void asm sideeffect "", "~{r4},~{r5},~{r6},~{r7},~{f2},~{f3},~{f4},~{f5}"()
  %r = call i64 @external_call(i64 %a)
  %s = add i64 %r, %b
  ret i64 %s
}

!0 = !{!"branch_weights", i32 50, i32 50}
!1 = !{!"branch_weights", i32 999, i32 1}
