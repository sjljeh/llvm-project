; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF

; Verify Commit 10 hardware rotating-register software pipelining plugged into
; LLVM's generic MachinePipeliner (br.ctop counted loops + br.wtop while-loops)
; under Legacy PM and LLVM 24 NPM, with -verify-machineinstrs, llvm-ias -N so
; (zero DV warnings), and SCRA unwind descriptors (.save ar.pfs / pr / ar.lc)
; on both WinCOFF and ELF64.

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN:   pfs_gr
; UNWIND-WIN:   preds_gr
; UNWIND-WIN:   lc_gr
; UNWIND-ELF: UnwindInformation {

declare void @ext_callee(i64)

; 1. Counted integer reduction loop (trip=0 guarded) -> 1-bundle br.ctop kernel
;    with sor=8, Save*Regs >= r(32+8) (r40/r41/r42), live-out extraction before
;    clrrrb, and full SCRA saves/restores for ar.pfs, pr, ar.lc.
define i64 @counted_sum_i64(ptr readonly %a, i64 %n) {
; WIN-LABEL:   .proc .counted_sum_i64
; ELF-LABEL:   .proc counted_sum_i64
; CHECK:       .save ar.pfs, r40
; CHECK:       alloc r40 = ar.pfs, 0, {{[0-9]+}}, 0, 8
; CHECK-DAG:   .save pr, r4{{[12]}}
; CHECK-DAG:   .save ar.lc, r4{{[12]}}
; CHECK-DAG:   cmp.lt.unc
; CHECK:       br.cond
; CHECK:       mov.i ar.lc =
; CHECK:       clrrrb
; CHECK:       mov pr.rot = 65536
; CHECK:       mov.i ar.ec = 2
; CHECK:       (p16) ld8 r34 = [{{r[0-9]+}}], 8
; CHECK:       (p17) add r32 = r33, r35
; CHECK:       br.ctop.dptk.few
; CHECK:       mov r8 = r33
; CHECK:       clrrrb
; CHECK-DAG:   mov pr = r4{{[12]}}, 65598
; CHECK-DAG:   mov.i ar.lc = r4{{[12]}}
; CHECK:       mov.i ar.pfs = r40
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %sum.next = add nsw i64 %sum, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 2. Counted FP transform / SAXPY loop -> 11-stage II=1 br.ctop kernel using
;    caller-saved rotating FRs f32..f43 with sor=0 (zero GR rotation cost!).
define void @counted_saxpy_f64(ptr noalias %dst, ptr noalias readonly %src,
                               double %a, double %b, i64 %n) {
; WIN-LABEL:   .proc .counted_saxpy_f64
; ELF-LABEL:   .proc counted_saxpy_f64
; CHECK:       .save ar.pfs, r3{{[5-9]}}
; CHECK:       alloc r3{{[5-9]}} = ar.pfs, 0, {{[0-9]+}}, 0, 0
; CHECK-DAG:   .save pr, r3{{[6-9]}}
; CHECK-DAG:   .save ar.lc, r3{{[6-9]}}
; CHECK:       mov.i ar.lc =
; CHECK:       clrrrb
; CHECK:       mov pr.rot = 65536
; CHECK:       mov.i ar.ec = 11
; CHECK-DAG:   (p16) ldfd f32 =
; CHECK-DAG:   (p22) fma.d.s0 f39 =
; CHECK-DAG:   (p26) stfd [{{r[0-9]+}}] = f43
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %ps = getelementptr inbounds double, ptr %src, i64 %i
  %pd = getelementptr inbounds double, ptr %dst, i64 %i
  %x = load double, ptr %ps, align 8
  %y = tail call double @llvm.fma.f64(double %x, double %a, double %b)
  store double %y, ptr %pd, align 8
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 3. Power-of-2 step counted loop (step = +2 with exact icmp ne) -> br.ctop
;    with shift-based ar.lc computation (extr.u) and sor >= 8.
define i64 @counted_step2_sum_i64(ptr readonly %a, i64 %n2) {
; WIN-LABEL:   .proc .counted_step2_sum_i64
; ELF-LABEL:   .proc counted_step2_sum_i64
; CHECK:       alloc r{{4[0-9]|5[0-9]}} = ar.pfs, 0, {{[0-9]+}}, 0, {{8|16}}
; CHECK-DAG:   .save pr,
; CHECK-DAG:   .save ar.lc,
; CHECK:       extr.u
; CHECK:       mov.i ar.lc =
; CHECK:       clrrrb
; CHECK:       mov pr.rot = 65536
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %bound = shl nuw nsw i64 %n2, 1
  %cmp0 = icmp sgt i64 %n2, 0
  br i1 %cmp0, label %loop.preheader, label %exit

loop.preheader:
  br label %loop

loop:
  %i = phi i64 [ 0, %loop.preheader ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %loop.preheader ], [ %acc.next, %loop ]
  %p0 = getelementptr inbounds i64, ptr %a, i64 %i
  %v0 = load i64, ptr %p0, align 8
  %mix = xor i64 %v0, %i
  %acc.next = add nsw i64 %acc, %mix
  %i.next = add nuw nsw i64 %i, 2
  %cond = icmp ne i64 %i.next, %bound
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 4. Data-dependent while-loop -> (p16) br.wtop.dptk.many using rotating stage
;    predicates p17.., mov pr.rot = 131072 (0x20000), stage-0 .unc compare
;    writing p16, ar.ec drain, .save ar.pfs & .save pr (no ar.lc save needed!).
define ptr @while_scale_f64(ptr noalias %dst, ptr noalias readonly %src,
                            double %a) {
; WIN-LABEL:   .proc .while_scale_f64
; ELF-LABEL:   .proc while_scale_f64
; CHECK:       .save ar.pfs, r{{3[5-9]|4[0-9]}}
; CHECK:       alloc r{{3[5-9]|4[0-9]}} = ar.pfs, 0, {{[0-9]+}}, 0, {{0|8|16}}
; CHECK:       .save pr, r{{3[6-9]|4[0-9]}}
; CHECK-NOT:   .save ar.lc
; CHECK:       clrrrb
; CHECK:       mov pr.rot = 131072
; CHECK:       mov.i ar.ec =
; CHECK:       (p17) cmp{{4?}}.eq.unc p0, p16 = 0,
; CHECK:       (p16) br.wtop.dptk.few
; CHECK:       clrrrb
; CHECK:       mov pr = {{r[0-9]+}}, 65598
; CHECK:       mov.i ar.pfs =
; CHECK:       br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %p = phi ptr [ %src, %entry ], [ %p.next, %loop ]
  %q = phi ptr [ %dst, %entry ], [ %q.next, %loop ]
  %p.next = getelementptr inbounds i32, ptr %p, i64 1
  %q.next = getelementptr inbounds double, ptr %q, i64 1
  %v = load i32, ptr %p, align 4
  %d = sitofp i32 %v to double
  %r = fmul double %d, %a
  store double %r, ptr %q, align 8
  %cond = icmp ne i32 %v, 0
  br i1 %cond, label %loop, label %exit

exit:
  ret ptr %q.next
}

; 5. Negative: call inside loop must NEVER be pipelined.
define void @neg_call_in_loop(ptr readonly %a, i64 %n) {
; WIN-LABEL:   .proc .neg_call_in_loop
; ELF-LABEL:   .proc neg_call_in_loop
; CHECK-NOT:   br.ctop
; CHECK-NOT:   br.wtop
; CHECK:       br.ret.{{sptk|dpnt}}.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  tail call void @ext_callee(i64 %v)
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 6. Negative: volatile memory operation must NEVER be pipelined.
define i64 @neg_volatile_in_loop(ptr readonly %a, i64 %n) {
; WIN-LABEL:   .proc .neg_volatile_in_loop
; ELF-LABEL:   .proc neg_volatile_in_loop
; CHECK-NOT:   br.ctop
; CHECK-NOT:   br.wtop
; CHECK:       br.ret.{{sptk|dpnt}}.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %sum.next = add nsw i64 %sum, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 7. Negative: inline assembly inside loop must NEVER be pipelined.
define i64 @neg_inline_asm_in_loop(ptr readonly %a, i64 %n) {
; WIN-LABEL:   .proc .neg_inline_asm_in_loop
; ELF-LABEL:   .proc neg_inline_asm_in_loop
; CHECK-NOT:   br.ctop
; CHECK-NOT:   br.wtop
; CHECK:       br.ret.{{sptk|dpnt}}.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %t = tail call i64 asm "add $0 = $1, $2", "=r,r,r"(i64 %sum, i64 %v)
  %sum.next = add nsw i64 %t, 1
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 8. Negative: atomicrmw inside loop must NEVER be pipelined.
define i64 @neg_atomic_in_loop(ptr %a, i64 %n) {
; WIN-LABEL:   .proc .neg_atomic_in_loop
; ELF-LABEL:   .proc neg_atomic_in_loop
; CHECK-NOT:   br.ctop
; CHECK-NOT:   br.wtop
; CHECK:       br.ret.{{sptk|dpnt}}.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = atomicrmw add ptr %p, i64 1 seq_cst
  %sum.next = add nsw i64 %sum, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 9. Negative: optsize function must NEVER be pipelined.
define i64 @neg_optsize_loop(ptr readonly %a, i64 %n) optsize {
; WIN-LABEL:   .proc .neg_optsize_loop
; ELF-LABEL:   .proc neg_optsize_loop
; CHECK-NOT:   br.ctop
; CHECK-NOT:   br.wtop
; CHECK:       br.ret.{{sptk|dpnt}}.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %sum.next = add nsw i64 %sum, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 10. Regression: post-increment store as IV step must NEVER be deleted as dead
;     loop control (st8 must remain intact).
define void @counted_fill_i64(ptr %dst, ptr %end, i64 %val) {
; WIN-LABEL:   .proc .counted_fill_i64
; ELF-LABEL:   .proc counted_fill_i64
; CHECK:       st8 [{{r[0-9]+}}] =
; CHECK:       br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %p = phi ptr [ %dst, %entry ], [ %p.next, %loop ]
  store i64 %val, ptr %p, align 8
  %p.next = getelementptr inbounds i64, ptr %p, i64 1
  %cond = icmp ne ptr %p.next, %end
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 11. Regression: undef-initialized loop PHI must not crash LiveIntervals or
;     MachineVerifier.
define i64 @neg_undef_phi_init(ptr readonly %a, i64 %n) {
; WIN-LABEL:   .proc .neg_undef_phi_init
; ELF-LABEL:   .proc neg_undef_phi_init
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ undef, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %acc.next = add nsw i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 12. Regression: two sequential SWP loops with a live-through argument across
;     split exit edges (tests LIS live-through refresh + clrrrb isolation).
define i64 @two_swp_loops_live_through(ptr readonly %a, ptr readonly %b, i64 %n, i64 %bias) {
; WIN-LABEL:   .proc .two_swp_loops_live_through
; ELF-LABEL:   .proc two_swp_loops_live_through
; CHECK:       alloc r{{4[0-9]|5[0-9]}} = ar.pfs, 0, {{[0-9]+}}, 0, {{8|16}}
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop1, label %mid

loop1:
  %i1 = phi i64 [ 0, %entry ], [ %i1.next, %loop1 ]
  %s1 = phi i64 [ 0, %entry ], [ %s1.next, %loop1 ]
  %p1 = getelementptr inbounds i64, ptr %a, i64 %i1
  %v1 = load i64, ptr %p1, align 8
  %s1.next = add nsw i64 %s1, %v1
  %i1.next = add nuw nsw i64 %i1, 1
  %c1 = icmp slt i64 %i1.next, %n
  br i1 %c1, label %loop1, label %mid

mid:
  %r1 = phi i64 [ 0, %entry ], [ %s1.next, %loop1 ]
  %cmp1 = icmp sgt i64 %n, 0
  br i1 %cmp1, label %loop2, label %exit

loop2:
  %i2 = phi i64 [ 0, %mid ], [ %i2.next, %loop2 ]
  %s2 = phi i64 [ %r1, %mid ], [ %s2.next, %loop2 ]
  %p2 = getelementptr inbounds i64, ptr %b, i64 %i2
  %v2 = load i64, ptr %p2, align 8
  %s2.next = add nsw i64 %s2, %v2
  %i2.next = add nuw nsw i64 %i2, 1
  %c2 = icmp slt i64 %i2.next, %n
  br i1 %c2, label %loop2, label %exit

exit:
  %r2 = phi i64 [ %r1, %mid ], [ %s2.next, %loop2 ]
  %final = add nsw i64 %r2, %bias
  ret i64 %final
}

declare double @llvm.fma.f64(double, double, double)
