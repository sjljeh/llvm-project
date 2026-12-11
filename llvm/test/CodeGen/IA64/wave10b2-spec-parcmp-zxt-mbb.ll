; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s -o %t.win.o
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s -o %t.elf.o

declare i64 @ext_work(i64)
declare i64 @ext_alt(i64)

; 1. P3 + P10: Tiny 1-instruction early return predicates directly into
;    `(p) br.ret.sptk.many b0` even at low exit probability, and control
;    speculation hoists `ld8.s` right across the predicated early return.
; ELF-LABEL: early_ret_spec_load:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: (p{{[0-9]+}}) br.ret.{{(sptk|dpnt|spnt)}}.many b0
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN-LABEL: .early_ret_spec_load:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: (p{{[0-9]+}}) br.ret.{{(sptk|dpnt|spnt)}}.many b0
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
define i64 @early_ret_spec_load(ptr %p, ptr %q, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %ret_zero, label %hot, !prof !0

hot:
  %v0 = load i64, ptr %p, align 8
  %c = icmp eq i64 %v0, 0
  br i1 %c, label %done, label %more, !prof !0

more:
  %v1 = load i64, ptr %q, align 8
  %s = add i64 %v0, %v1
  %r = xor i64 %s, %x
  ret i64 %r

done:
  ret i64 %x

ret_zero:
  ret i64 0
}

; 2. P3: Chained 2-deep speculative load (`ld8.s` -> `ld8.s`) across a guard
;    with co-issued `chk.s` checks and split cold recovery.
; ELF-LABEL: chained_two_deep_spec_load:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: .section .text.split.chained_two_deep_spec_load,"ax",@progbits
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN-LABEL: .chained_two_deep_spec_load:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: .section .text$zy,"xr"
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
define i64 @chained_two_deep_spec_load(ptr %pp, i64 %x) {
entry:
  %isnull = icmp eq ptr %pp, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %p1 = load ptr, ptr %pp, align 8
  %v = load i64, ptr %p1, align 8
  %pi = ptrtoint ptr %p1 to i64
  %s0 = add i64 %v, %pi
  %s = add i64 %s0, %x
  %res = call i64 @ext_work(i64 %s)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 3. P3: Post-increment speculative load inside a loop body with recovery
;    block rewinding the updated address register before re-executing the load.
; ELF-LABEL: postinc_spec_loop:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}], 8
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN-LABEL: .postinc_spec_loop:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}], 8
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
define i64 @postinc_spec_loop(ptr %p0, ptr %guards, i64 %n) {
entry:
  %init = call i64 @ext_work(i64 %n)
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inext, %latch ]
  %p = phi ptr [ %p0, %entry ], [ %pnext, %latch ]
  %g = phi ptr [ %guards, %entry ], [ %gnext, %latch ]
  %sum = phi i64 [ %init, %entry ], [ %sum1, %latch ]
  %gv = load i64, ptr %g, align 8
  %skip = icmp eq i64 %gv, 0
  br i1 %skip, label %cold_exit, label %latch, !prof !0

latch:
  %v = load i64, ptr %p, align 8
  %pnext = getelementptr inbounds i64, ptr %p, i64 1
  %gnext = getelementptr inbounds i64, ptr %g, i64 1
  %sum1 = add i64 %sum, %v
  %inext = add nuw nsw i64 %i, 1
  %cont = icmp slt i64 %inext, %n
  br i1 %cont, label %loop, label %exit

cold_exit:
  %fb = call i64 @ext_alt(i64 %sum)
  ret i64 %fb

exit:
  %out = phi i64 [ %init, %entry ], [ %sum1, %latch ]
  ret i64 %out
}

; 4. P7: Intra-MBB parallel compare SSA peephole folds `(a == b) || (c == d)`
;    directly into `cmp.eq.unc` + `cmp.eq.or` (or `cmp.eq.or.andcm`) without
;    falling back to `cmp.eq.or ... = r0, r0`.
; ELF-LABEL: intra_mbb_par_cmp_or:
; ELF: cmp.eq.unc
; ELF: cmp.eq.or
; ELF-NOT: cmp.eq.or p{{[0-9]+}}, p0 = r0, r0
; WIN-LABEL: .intra_mbb_par_cmp_or:
; WIN: cmp.eq.unc
; WIN: cmp.eq.or
; WIN-NOT: cmp.eq.or p{{[0-9]+}}, p0 = r0, r0
define i64 @intra_mbb_par_cmp_or(i64 %a, i64 %b, i64 %c, i64 %d) {
entry:
  %c1 = icmp eq i64 %a, %b
  %c2 = icmp eq i64 %c, %d
  %or = or i1 %c1, %c2
  %res = zext i1 %or to i64
  ret i64 %res
}

; 5. P7: Leaf function using scratch-only ANTIDEP_CRITICAL must never force
;    an `alloc` instruction while breaking scratch WAW/WAR anti-dependencies.
; ELF-LABEL: leaf_scratch_antidep:
; ELF-NOT: alloc
; ELF: br.ret.sptk.many b0
; WIN-LABEL: .leaf_scratch_antidep:
; WIN-NOT: alloc
; WIN: br.ret.sptk.many b0
define i64 @leaf_scratch_antidep(i64 %a, i64 %b, i64 %c, i64 %d) {
entry:
  %t0 = add i64 %a, 7
  %t1 = xor i64 %t0, %b
  %t2 = add i64 %c, 13
  %t3 = sub i64 %t2, %d
  %t4 = or i64 %t1, %t3
  %t5 = add i64 %t4, %a
  ret i64 %t5
}

; 6. P8: CFG-wide RPO zero-extension width dataflow eliminates redundant `zxt4`
;    in successor blocks when the register was loaded by `ld4` in entry.
; ELF-LABEL: cross_bb_zxt4_elim:
; ELF: ld4
; ELF-NOT: zxt4
; ELF: br.ret.sptk.many b0
; WIN-LABEL: .cross_bb_zxt4_elim:
; WIN: ld4
; WIN-NOT: zxt4
; WIN: br.ret.sptk.many b0
define i64 @cross_bb_zxt4_elim(ptr %p, i64 %flag) {
entry:
  %v = load i32, ptr %p, align 4
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %bb1, label %bb2

bb1:
  %z1 = zext i32 %v to i64
  %r1 = add i64 %z1, 11
  ret i64 %r1

bb2:
  %z2 = zext i32 %v to i64
  %r2 = add i64 %z2, 29
  ret i64 %r2
}

; 7. P8: Direct predicated increment folds `PSEUDO_SELECT_GR(tmp, p, 1, r0)` +
;    `add acc = acc, tmp` into a single predicated `(p) adds acc = 1, acc`.
; ELF-LABEL: predicated_inc_adds:
; ELF: (p{{[0-9]+}}) adds r{{[0-9]+}} = 1, r{{[0-9]+}}
; WIN-LABEL: .predicated_inc_adds:
; WIN: (p{{[0-9]+}}) adds r{{[0-9]+}} = 1, r{{[0-9]+}}
define i64 @predicated_inc_adds(i64 %acc, i64 %x) {
entry:
  %c = icmp eq i64 %x, 0
  %inc = zext i1 %c to i64
  %res = add i64 %acc, %inc
  ret i64 %res
}

; 8. P8: `ar.lc` setup folds preceding `adds cnt = 1, n` directly into
;    `mov.i ar.lc = n` (eliding `adds -1` completely).
; ELF-LABEL: loop_setup_fold_plus1:
; ELF-NOT: adds r{{[0-9]+}} = -1,
; ELF: mov.i ar.lc = r{{[0-9]+}}
; ELF: br.{{cloop|ctop}}.sptk.few
; WIN-LABEL: .loop_setup_fold_plus1:
; WIN-NOT: adds r{{[0-9]+}} = -1,
; WIN: mov.i ar.lc = r{{[0-9]+}}
; WIN: br.{{cloop|ctop}}.sptk.few
define i64 @loop_setup_fold_plus1(ptr %a, i64 %n) {
entry:
  %trip = add nuw i64 %n, 1
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inext, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc1, %loop ]
  %gep = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %gep, align 8
  %acc1 = add i64 %acc, %v
  %inext = add nuw i64 %i, 1
  %done = icmp eq i64 %inext, %trip
  br i1 %done, label %exit, label %loop

exit:
  ret i64 %acc1
}

; 9. P9: Indirect-call plabel loading uses post-increment `ld8 r = [fptr], 8`
;    even when `fptr` arrives in a stacked argument register (`r32`) that is
;    dead after the call, plus pre-sched2 GP restore co-scheduled cleanly.
; ELF-LABEL: indirect_call_postinc_plabel:
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}], 8
; ELF: ld8 r1 = [r{{[0-9]+}}]
; ELF: br.call.sptk.many b0 = b6
; WIN-LABEL: .indirect_call_postinc_plabel:
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}], 8
; WIN: ld8 r1 = [r{{[0-9]+}}]
; WIN: br.call.sptk.many b0 = b6
define i64 @indirect_call_postinc_plabel(ptr %fn, i64 %x) {
entry:
  %r = call i64 %fn(i64 %x)
  %r2 = call i64 @ext_work(i64 %r)
  ret i64 %r2
}

; 10. P10: Safe `.mbb` fallthrough branch fusion and tiny predicated returns.
; ELF-LABEL: mbb_fallthrough_call:
; ELF: br.call.sptk.many b0 = ext_work
; ELF: br.ret.sptk.many b0
; WIN-LABEL: .mbb_fallthrough_call:
; WIN: br.call.sptk.many b0 = .ext_work
; WIN: br.ret.sptk.many b0
define i64 @mbb_fallthrough_call(i64 %cond, i64 %x) {
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %fast, label %slow

slow:
  %v = call i64 @ext_work(i64 %x)
  %r = add i64 %v, 1
  ret i64 %r

fast:
  ret i64 %x
}

!0 = !{!"branch_weights", i32 1, i32 99}
