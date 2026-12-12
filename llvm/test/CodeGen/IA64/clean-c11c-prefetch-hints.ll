; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -O2 -verify-machineinstrs < %s -o %t.it1.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.it1.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.it1.s -o %t.it1.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.it2.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.it2.s -o %t.it2.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.it2.npm.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.it2.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.it2.npm.s -o %t.it2.npm.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=montecito -O2 -verify-machineinstrs < %s -o %t.mont.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.mont.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.mont.s -o %t.mont.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=tukwila -O2 -verify-machineinstrs < %s -o %t.tuk.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.tuk.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.tuk.s -o %t.tuk.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s -o %t.poul.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.poul.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.poul.s -o %t.poul.obj
;
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -mcpu=itanium2 -filetype=obj %t.elf.s -o %t.elf.o

; Verify zero-cost post-bundling free-slot lfetch.nt1 / lfetch.excl.nt1 software
; prefetching, negative guards (rotating SWP kernels, chk.s bundles, tight
; zero-NOP loops), and .few/.many + .sptk/.dptk/.dpnt branch-hint calibration
; across all five Itanium microarchitectures (Itanium 1, Itanium 2, Montecito,
; Tukwila, Poulson) in both Legacy PM and LLVM 24 NPM.

declare i64 @ext_cold_handler(i64)

; 1. Zero-cost free-slot lfetch.nt1 on a strided read stream inside an innermost
;    loop with unfilled M/I NOP bubbles (FP division creates long latency shadow
;    with open NOP slots).
define double @read_stream_lfetch_nt1(ptr noalias nocapture readonly %a, i64 %n, double %scale) {
; WIN-LABEL:   .proc .read_stream_lfetch_nt1
; ELF-LABEL:   .proc read_stream_lfetch_nt1
; CHECK:       adds r{{[0-9]+}} = 128, r{{[0-9]+}}
; CHECK:       lfetch.nt1 [r{{[0-9]+}}]
; CHECK:       br.{{cloop|cond}}.dptk.{{few|many}}
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds double, ptr %a, i64 %i
  %v = load double, ptr %p, align 8
  %q = fdiv double %v, %scale
  %acc.next = fadd double %acc, %q
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  ret double %res
}

; 2. Zero-cost free-slot lfetch.excl.nt1 on a strided write stream inside an
;    innermost loop with unfilled M/I NOP bubbles.
define void @write_stream_lfetch_excl_nt1(ptr noalias nocapture %dst, i64 %n, double %num, double %den) {
; WIN-LABEL:   .proc .write_stream_lfetch_excl_nt1
; ELF-LABEL:   .proc write_stream_lfetch_excl_nt1
; CHECK:       adds r{{[0-9]+}} = 128, r{{[0-9]+}}
; CHECK:       lfetch.excl.nt1 [r{{[0-9]+}}]
; CHECK:       br.{{cloop|cond}}.dptk.{{few|many}}
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %cur = phi double [ %num, %entry ], [ %q, %loop ]
  %q = fdiv double %cur, %den
  %p = getelementptr inbounds double, ptr %dst, i64 %i
  store double %q, ptr %p, align 8
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  ret void
}

; 3. Negative: NEVER insert lfetch inside a hardware rotating-register SWP
;    kernel (br.ctop / br.wtop), where stacked registers r32.. rotate each cycle.
define i64 @neg_swp_rotating_no_lfetch(ptr noalias nocapture readonly %a, i64 %n) {
; WIN-LABEL:   .proc .neg_swp_rotating_no_lfetch
; ELF-LABEL:   .proc neg_swp_rotating_no_lfetch
; CHECK:       .body
; CHECK-NOT:   lfetch
; CHECK:       br.ctop.dptk.few
; CHECK-NOT:   lfetch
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

; 4. Negative: NEVER insert lfetch inside a bundle containing chk.s (and verify
;    0 DVs under llvm-ias -N so across all 5 CPUs).
define i64 @neg_chks_no_lfetch_in_bundle(ptr %arr, ptr %conds, i64 %n) {
; WIN-LABEL:   .proc .neg_chks_no_lfetch_in_bundle
; ELF-LABEL:   .proc neg_chks_no_lfetch_in_bundle
; CHECK:       { .m{{m|i|f|b}}{{i|b|f}}
; CHECK:       chk.s.
; CHECK-NOT:   lfetch
; CHECK:       }
; CHECK:       br.ret.sptk.many b0
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %latch ]
  %pc = getelementptr inbounds i32, ptr %conds, i64 %i
  %flag = load i32, ptr %pc, align 4
  %nz = icmp ne i32 %flag, 0
  br i1 %nz, label %load_arm, label %latch

load_arm:
  %pa = getelementptr inbounds ptr, ptr %arr, i64 %i
  %inner = load ptr, ptr %pa, align 8
  %val = load i64, ptr %inner, align 8
  %sum = add i64 %acc, %val
  br label %latch

latch:
  %acc.next = phi i64 [ %acc, %loop ], [ %sum, %load_arm ]
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %latch ]
  ret i64 %res
}

; 5. Calibrated branch hints:
;    - low-probability error branch -> .dpnt.few
;    - tight hot loop backedge (<= 6 bundles) -> .dptk.few
;    - unconditional return -> br.ret.sptk.many
;    - direct call -> br.call.sptk.many
;    - short unconditional intra-function jump -> br.cond.sptk.few
define i64 @calibrated_hints_basic(ptr nocapture readonly %a, i64 %n, i64 %guard) {
; WIN-LABEL:   .proc .calibrated_hints_basic
; ELF-LABEL:   .proc calibrated_hints_basic
; CHECK:       (p{{[0-9]+}}) br.cond.dpnt.few
; CHECK:       (p{{[0-9]+}}) br.cond.dptk.few
; CHECK:       br.ret.sptk.many b0
; CHECK:       br.call.sptk.many b0 =
; CHECK:       br.ret.sptk.many b0
entry:
  %bad = icmp eq i64 %guard, 0
  br i1 %bad, label %cold_err, label %hot_loop, !prof !0

cold_err:
  %err = call i64 @ext_cold_handler(i64 %n)
  ret i64 %err

hot_loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %hot_loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %hot_loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %hot_loop, label %done, !prof !1

done:
  ret i64 %acc.next
}

; 6. Large hot loop header (> 6 bundles) calibrates backedge to .dptk.many.
define i64 @large_loop_backedge_many(ptr nocapture %a, i64 %n) {
; WIN-LABEL:   .proc .large_loop_backedge_many
; ELF-LABEL:   .proc large_loop_backedge_many
; CHECK:       br.cloop.dptk.many
; CHECK:       br.ret.sptk.many b0
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 1, %entry ], [ %x8, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %x1 = sdiv i64 %v, 3
  %x2 = add i64 %x1, %acc
  %x3 = sdiv i64 %x2, 5
  %x4 = xor i64 %x3, %v
  %x5 = add i64 %x4, 7
  %x6 = mul i64 %x5, %acc
  %x7 = xor i64 %x6, %x2
  %x8 = add i64 %x7, %x4
  store volatile i64 %x8, ptr %p, align 8
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit, !prof !1

exit:
  %res = phi i64 [ 0, %entry ], [ %x8, %loop ]
  ret i64 %res
}

; 7. Negative: tight loop with every M-slot occupied by real loads/stores must
;    NEVER insert lfetch (zero extra bundles, zero extra cycles).
define i64 @neg_no_free_m_nop_slot(ptr noalias nocapture %a, ptr noalias nocapture %b, i64 %n) {
; WIN-LABEL:   .proc .neg_no_free_m_nop_slot
; ELF-LABEL:   .proc neg_no_free_m_nop_slot
; CHECK:       .body
; CHECK-NOT:   lfetch
; CHECK:       br.ret.{{sptk|dpnt}}.many b0
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %pa = getelementptr inbounds i64, ptr %a, i64 %i
  %pb = getelementptr inbounds i64, ptr %b, i64 %i
  %va = load volatile i64, ptr %pa, align 8
  store volatile i64 %va, ptr %pb, align 8
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit, !prof !1

exit:
  ret i64 %n
}

; 8. Unconditional branch to a large straight-line hot merge block (> 8 bundles)
;    calibrates to BR_UNCOND_SPTK_MANY (br.cond.sptk.many).
define i64 @uncond_branch_many_target(ptr nocapture %a, i64 %n, i64 %flag, ptr %fn) {
; WIN-LABEL:   .proc .uncond_branch_many_target
; ELF-LABEL:   .proc uncond_branch_many_target
; CHECK:       br.cond.sptk.many
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %prep_a, label %prep_b

prep_a:
  %s1 = call i64 %fn(i64 %n)
  br label %big_join

prep_b:
  %s2 = call i64 @ext_cold_handler(i64 %n)
  br label %big_join

big_join:
  %acc = phi i64 [ %s1, %prep_a ], [ %s2, %prep_b ]
  %v = load volatile i64, ptr %a, align 8
  %x1 = sdiv i64 %v, %acc
  %x2 = add i64 %x1, %acc
  %x3 = sdiv i64 %x2, %n
  %x4 = xor i64 %x3, %v
  %x5 = add i64 %x4, 11
  %x6 = mul i64 %x5, %acc
  store volatile i64 %x6, ptr %a, align 8
  %out = call i64 @ext_cold_handler(i64 %x6)
  %pos = icmp sgt i64 %out, 0
  br i1 %pos, label %exit_pos, label %exit_neg

exit_pos:
  %r1 = call i64 %fn(i64 %out)
  ret i64 %r1

exit_neg:
  %r2 = call i64 @ext_cold_handler(i64 %out)
  ret i64 %r2
}

; 9. Large-stride (>= 64B) read stream uses 256B (2 L2 cache lines) lookahead.
define double @large_stride_lfetch_256(ptr noalias nocapture readonly %a, i64 %n, double %scale) {
; WIN-LABEL:   .proc .large_stride_lfetch_256
; ELF-LABEL:   .proc large_stride_lfetch_256
; CHECK:       adds r{{[0-9]+}} = 256, r{{[0-9]+}}
; CHECK:       lfetch.nt1 [r{{[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  %idx = shl i64 %i, 3
  %p = getelementptr inbounds double, ptr %a, i64 %idx
  %v = load double, ptr %p, align 8
  %q = fdiv double %v, %scale
  %acc.next = fadd double %acc, %q
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  ret double %res
}

!0 = !{!"branch_weights", i32 1, i32 100}
!1 = !{!"branch_weights", i32 100, i32 1}
