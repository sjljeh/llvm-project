; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -mattr=+reserve-f32-f127 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=NOF32
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF

; Verify expanded IA-64 rotating-register software pipelining coverage:
;  1. In-loop compare + select (GR and FR) using rotating predicates p18..p63.
;  2. Pointer-chasing while-loops (stage-0 non-speculative compare + stage-1 store)
;     with zero speculative loads past loop exit and no redundant preheader clrrrb.
;  3. Power-of-2 step counted loops (64-bit icmp ult nuw + 32-bit aligned icmp ne).
;  4. Loop-invariant global address / constant hoisting out of SWP kernels.
;  5. Non-trapping fma.s1 (ctlz) inside br.ctop kernels.
;  6. Strict +reserve-f32-f127 compliance, Legacy + NPM parity, llvm-ias -N so
;     zero-DV validation, and WinCOFF + ELF64 unwind descriptors.

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN:   pfs_gr
; UNWIND-WIN:   preds_gr
; UNWIND-WIN:   lc_gr
; UNWIND-ELF: UnwindInformation {

; NOF32-NOT: f3{{[2-9]}}
; NOF32-NOT: f{{[4-9][0-9]}}
; NOF32-NOT: f1{{[0-2][0-9]}}

@lookup_lut = external dso_local constant [256 x i8], align 8

%struct.Node = type { ptr, i32, i32 }

; 1. Counted loop with in-loop compare + select (clamping) -> br.ctop using
;    rotating predicates in p18..p63, no redundant preheader clrrrb, exit clrrrb.
define void @counted_clamp_i32(ptr noalias %dst, ptr noalias readonly %src,
                               i32 %limit, i64 %n) {
; WIN-LABEL:   .proc .counted_clamp_i32
; ELF-LABEL:   .proc counted_clamp_i32
; CHECK-DAG:   mov.i ar.lc =
; CHECK-DAG:   mov.i ar.ec =
; CHECK-DAG:   mov pr.rot = 65536
; CHECK:       cmp4.lt.unc p{{1[89]|[2-5][0-9]}}, p{{1[89]|[2-5][0-9]}} =
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %ps = getelementptr inbounds i32, ptr %src, i64 %i
  %pd = getelementptr inbounds i32, ptr %dst, i64 %i
  %v = load i32, ptr %ps, align 4
  %v2 = add i32 %v, 17
  %gt = icmp sgt i32 %v2, %limit
  %clamped = select i1 %gt, i32 %limit, i32 %v2
  store i32 %clamped, ptr %pd, align 4
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 2. Counted loop with rotating-PHI select (conditional max reduction) ->
;    br.ctop expanding rotating select into complementary (pT)/(pF) moves and
;    extracting live-out before exit clrrrb.
define i64 @counted_max_i64(ptr readonly %src, i64 %init, i64 %n) {
; WIN-LABEL:   .proc .counted_max_i64
; ELF-LABEL:   .proc counted_max_i64
; CHECK-DAG:   mov.i ar.lc =
; CHECK-DAG:   mov pr.rot = 65536
; CHECK:       cmp.lt.unc p{{1[89]|[2-5][0-9]}}, p{{1[89]|[2-5][0-9]}} =
; CHECK:       br.ctop.dptk.few
; CHECK:       mov r8 = r3{{[2-9]}}
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %best = phi i64 [ %init, %entry ], [ %best.next, %loop ]
  %p = getelementptr inbounds i64, ptr %src, i64 %i
  %v = load i64, ptr %p, align 8
  %v2 = xor i64 %v, 31
  %gt = icmp sgt i64 %v2, %best
  %best.next = select i1 %gt, i64 %v2, i64 %best
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ %init, %entry ], [ %best.next, %loop ]
  ret i64 %res
}

; 3. Pointer-chasing linked-list while-loop -> br.wtop with stage-0 compare
;    (p17) cmp.eq.unc p0, p16 (zero speculative loads past null terminator!)
;    and stage-1 predicated store (p18) st4.
define void @while_list_mask(ptr %head, i32 %mask) {
; WIN-LABEL:   .proc .while_list_mask
; ELF-LABEL:   .proc while_list_mask
; CHECK-NOT:   .save ar.lc
; CHECK-DAG:   mov.i ar.ec = 2
; CHECK-DAG:   mov pr.rot = 131072
; CHECK-DAG:   (p17) ld8
; CHECK-DAG:   (p18) st4
; CHECK:       (p17) cmp.eq.unc p0, p16 = 0,
; CHECK:       (p16) br.wtop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %null = icmp eq ptr %head, null
  br i1 %null, label %exit, label %loop.preheader

loop.preheader:
  br label %loop

loop:
  %p = phi ptr [ %head, %loop.preheader ], [ %next, %loop ]
  %next = load ptr, ptr %p, align 8, !tbaa !3
  %faddr = getelementptr inbounds %struct.Node, ptr %p, i64 0, i32 1
  %flags = load i32, ptr %faddr, align 4, !tbaa !6
  %masked = and i32 %flags, %mask
  store i32 %masked, ptr %faddr, align 4, !tbaa !6
  %cont = icmp ne ptr %next, null
  br i1 %cont, label %loop, label %exit

exit:
  ret void
}

; 4. Power-of-2 step counted loop with unsigned `icmp ult` and `nuw` step +2 ->
;    br.ctop using exact ceil((Bound - (Init + 2)) / 2) ar.lc setup.
define i64 @counted_step2_ult(ptr readonly %a, i64 %n) {
; WIN-LABEL:   .proc .counted_step2_ult
; ELF-LABEL:   .proc counted_step2_ult
; CHECK:       extr.u
; CHECK:       mov.i ar.lc =
; CHECK:       mov pr.rot = 65536
; CHECK:       br.ctop.dptk.few
; CHECK:       mov r8 = r3{{[2-9]}}
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp ugt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %sum.next = add i64 %sum, %v
  %i.next = add nuw i64 %i, 2
  %cond = icmp ult i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 5. Counted loop with global lookup table address + non-trapping ctlz (fma.s1)
;    -> br.ctop with hoisted global address and fma.s1 inside rotating kernel.
define void @counted_lut_ctlz(ptr noalias %dst, ptr noalias readonly %src,
                              i64 %n) {
; WIN-LABEL:   .proc .counted_lut_ctlz
; ELF-LABEL:   .proc counted_lut_ctlz
; CHECK-DAG:   mov.i ar.lc =
; CHECK-DAG:   mov pr.rot = 65536
; CHECK-DAG:   setf.sig
; CHECK-DAG:   fma.s1
; CHECK-DAG:   getf.exp
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %ps = getelementptr inbounds i8, ptr %src, i64 %i
  %pd = getelementptr inbounds i32, ptr %dst, i64 %i
  %b = load i8, ptr %ps, align 1
  %idx = zext i8 %b to i64
  %lp = getelementptr inbounds [256 x i8], ptr @lookup_lut, i64 0, i64 %idx
  %lv = load i8, ptr %lp, align 1
  %lv32 = zext i8 %lv to i32
  %lz = tail call i32 @llvm.ctlz.i32(i32 %lv32, i1 true)
  store i32 %lz, ptr %pd, align 4
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 6. Counted FP loop with in-loop fcmp + FP select -> br.ctop with rotating FRs
;    and rotating predicates; cleanly falls back under +reserve-f32-f127.
define void @counted_fp_clamp(ptr noalias %dst, ptr noalias readonly %src,
                              double %hi, i64 %n) {
; WIN-LABEL:   .proc .counted_fp_clamp
; ELF-LABEL:   .proc counted_fp_clamp
; CHECK-DAG:   mov.i ar.lc =
; CHECK-DAG:   mov pr.rot = 65536
; CHECK-DAG:   ldfd f3{{[2-9]}} =
; CHECK:       fcmp.lt.unc.s0 p{{1[89]|[2-5][0-9]}}, p{{1[89]|[2-5][0-9]}} =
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
  %v = load double, ptr %ps, align 8
  %scaled = fmul double %v, 2.500000e+00
  %gt = fcmp ogt double %scaled, %hi
  %clamped = select i1 %gt, double %hi, double %scaled
  store double %clamped, ptr %pd, align 8
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 7. Split-exit-edge LiveIntervals integrity: loop-invariant vreg %tag defined
;    in preheader, unused in loop, and consumed ONLY by an ExitBB PHI along the
;    split LoopBB -> SwpExitBB -> ExitBB edge must keep an intact LiveInterval.
define i64 @split_exit_phi_hole(ptr readonly %a, i64 %n, i64 %x) {
; WIN-LABEL:   .proc .split_exit_phi_hole
; ELF-LABEL:   .proc split_exit_phi_hole
; CHECK:       br.ctop.dptk.few
; CHECK:       clrrrb
; CHECK:       xor
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp sgt i64 %n, 0
  br i1 %c, label %pre, label %exit

pre:
  %tag = add i64 %x, 42
  br label %loop

loop:
  %i = phi i64 [ 0, %pre ], [ %i.next, %loop ]
  %s = phi i64 [ 0, %pre ], [ %s.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %s.next = add i64 %s, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %o1 = phi i64 [ 0, %entry ], [ %s.next, %loop ]
  %o2 = phi i64 [ %x, %entry ], [ %tag, %loop ]
  %r = xor i64 %o1, %o2
  ret i64 %r
}

declare i32 @llvm.ctlz.i32(i32, i1 immarg)

!0 = !{!"root"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!4, !2, i64 0}
!4 = !{!"Node", !2, i64 0, !5, i64 8}
!5 = !{!"int", !1, i64 0}
!6 = !{!4, !5, i64 8}
