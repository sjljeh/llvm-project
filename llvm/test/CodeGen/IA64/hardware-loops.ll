; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=WIN-UNWIND
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.npm.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.npm.s -o %t.npm.obj
;
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -mcpu=itanium2 -filetype=obj %t.elf.s -o %t.elf.o
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=ELF-UNWIND
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -ia64-hardware-loops=false -verify-machineinstrs < %s -o %t.off.s
; RUN: FileCheck %s --check-prefix=OFF < %t.off.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.off.s -o %t.off.obj

; Verify IA-64 hardware counted loops (`ar.lc` + `br.cloop`) via LLVM's
; HardwareLoops pass across both Legacy PM and LLVM 24 NPM, WinCOFF and ELF,
; including zero-trip guards, constant simm8 and large trip counts, 32-bit
; signed/unsigned trip counts, calls inside counted loops, multi-exit loops,
; innermost-only nested loops, inline-asm / high-cost SCEV rejection, callee-
; saved ar.lc unwind emission, and seamless br.ctop rotating SWP preservation.

declare i64 @ext_step(i64)

; 1. Dynamic i64 trip count with zero-trip entry guard: must check n > 0 BEFORE
;    loading ar.lc (so n == 0 never enters with ar.lc = -1), save/restore ar.lc
;    with .save ar.lc, and close the loop with br.cloop.
define i64 @dynamic_trip_count(ptr nocapture readonly %a, i64 %n) {
; WIN-LABEL: .proc .dynamic_trip_count
; ELF-LABEL: .proc dynamic_trip_count
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     br.cond.
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
; OFF-LABEL: .proc .dynamic_trip_count
; OFF-NOT:   br.cloop
; OFF:       .endp .dynamic_trip_count
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 2. Constant trip count fitting in simm8 (N = 16 -> ar.lc = 15 via mov.i imm8).
define i64 @const_trip_count_imm8(ptr nocapture readonly %a) {
; WIN-LABEL: .proc .const_trip_count_imm8
; ELF-LABEL: .proc const_trip_count_imm8
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = 15
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = add i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp ult i64 %i.next, 16
  br i1 %more, label %loop, label %exit

exit:
  ret i64 %acc.next
}

; 3. Large constant trip count exceeding simm8 (N = 1000 -> ar.lc = 999 via GR).
define i64 @const_trip_count_large(ptr nocapture readonly %a) {
; WIN-LABEL: .proc .const_trip_count_large
; ELF-LABEL: .proc const_trip_count_large
; CHECK-DAG: adds [[CNT:r[0-9]+]] = 999, r0
; CHECK-DAG: .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = [[CNT]]
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = add i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp ult i64 %i.next, 1000
  br i1 %more, label %loop, label %exit

exit:
  ret i64 %acc.next
}

; 4. Tiny constant trip counts (N = 1 and N = 2) must NOT emit br.cloop.
define i64 @const_trip_count_two_skipped(ptr nocapture readonly %a) {
; WIN-LABEL: .proc .const_trip_count_two_skipped
; ELF-LABEL: .proc const_trip_count_two_skipped
; CHECK-NOT: br.cloop
; CHECK-NOT: ar.lc
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = add i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp ult i64 %i.next, 2
  br i1 %more, label %loop, label %exit

exit:
  ret i64 %acc.next
}

define i64 @const_trip_count_one_skipped(ptr nocapture readonly %a) {
; WIN-LABEL: .proc .const_trip_count_one_skipped
; ELF-LABEL: .proc const_trip_count_one_skipped
; CHECK-NOT: br.cloop
; CHECK-NOT: ar.lc
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = add i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp ult i64 %i.next, 1
  br i1 %more, label %loop, label %exit

exit:
  ret i64 %acc.next
}

; 5. 32-bit unsigned trip count (safe up to UINT32_MAX via zero-extension to i64
;    and zero-trip guard).
define i64 @u32_zext_trip_count(ptr nocapture readonly %a, i32 %n) {
; WIN-LABEL: .proc .u32_zext_trip_count
; ELF-LABEL: .proc u32_zext_trip_count
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     br.cond.
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %nz = icmp ne i32 %n, 0
  br i1 %nz, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %idx = zext i32 %i to i64
  %p = getelementptr inbounds i64, ptr %a, i64 %idx
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  %i.next = add nuw i32 %i, 1
  %more = icmp ne i32 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 6. 32-bit signed trip count (safe up to INT32_MAX with n > 0 entry guard).
define i64 @s32_trip_count(ptr nocapture readonly %a, i32 %n) {
; WIN-LABEL: .proc .s32_trip_count
; ELF-LABEL: .proc s32_trip_count
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     br.cond.
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %pos = icmp sgt i32 %n, 0
  br i1 %pos, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %idx = zext i32 %i to i64
  %p = getelementptr inbounds i64, ptr %a, i64 %idx
  %v = load volatile i64, ptr %p, align 8
  %acc.next = add i64 %acc, %v
  %i.next = add nuw nsw i32 %i, 1
  %more = icmp slt i32 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 7. Counted loop containing an external call: ar.lc is callee-saved across
;    calls in both Win64 and ELF64 IA-64 ABIs, so br.cloop is legal & profitable!
define i64 @loop_with_call(ptr nocapture readonly %a, i64 %n) {
; WIN-LABEL: .proc .loop_with_call
; ELF-LABEL: .proc loop_with_call
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %r = call i64 @ext_step(i64 %v)
  %acc.next = add i64 %acc, %r
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 8. Multi-exit loop (early break + counted latch): latch uses br.cloop while
;    early break remains a predicated branch.
define i64 @multi_exit_loop(ptr nocapture readonly %a, i64 %n, i64 %sentinel) {
; WIN-LABEL: .proc .multi_exit_loop
; ELF-LABEL: .proc multi_exit_loop
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     (p{{[0-9]+}}) br.cond.
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %not_found

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %hit = icmp eq i64 %v, %sentinel
  br i1 %hit, label %found, label %latch

latch:
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %not_found

found:
  ret i64 %i

not_found:
  ret i64 -1
}

; 9. Nested loops: ONLY the innermost loop uses ar.lc / br.cloop; the outer loop
;    uses a normal conditional branch (single br.cloop in the procedure).
define i64 @nested_loops_innermost_only(ptr nocapture readonly %mat, i64 %rows, i64 %cols) {
; WIN-LABEL: .proc .nested_loops_innermost_only
; ELF-LABEL: .proc nested_loops_innermost_only
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.cloop.
; CHECK-NOT: br.cloop
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %rpos = icmp sgt i64 %rows, 0
  %cpos = icmp sgt i64 %cols, 0
  %both = and i1 %rpos, %cpos
  br i1 %both, label %outer, label %done

outer:
  %r = phi i64 [ 0, %entry ], [ %r.next, %outer.latch ]
  %sum.out = phi i64 [ 0, %entry ], [ %sum.in.next, %outer.latch ]
  %rowoff = mul nsw i64 %r, %cols
  br label %inner

inner:
  %c = phi i64 [ 0, %outer ], [ %c.next, %inner ]
  %sum.in = phi i64 [ %sum.out, %outer ], [ %sum.in.next, %inner ]
  %idx = add nsw i64 %rowoff, %c
  %p = getelementptr inbounds i64, ptr %mat, i64 %idx
  %v = load volatile i64, ptr %p, align 8
  %sum.in.next = add i64 %sum.in, %v
  %c.next = add nuw nsw i64 %c, 1
  %more.c = icmp slt i64 %c.next, %cols
  br i1 %more.c, label %inner, label %outer.latch

outer.latch:
  %r.next = add nuw nsw i64 %r, 1
  %more.r = icmp slt i64 %r.next, %rows
  br i1 %more.r, label %outer, label %done

done:
  %res = phi i64 [ 0, %entry ], [ %sum.in.next, %outer.latch ]
  ret i64 %res
}

; 10. Negative: loop containing inline assembly must NOT convert to br.cloop.
define i64 @neg_inline_asm(ptr nocapture readonly %a, i64 %n) {
; WIN-LABEL: .proc .neg_inline_asm
; ELF-LABEL: .proc neg_inline_asm
; CHECK-NOT: br.cloop
; CHECK-NOT: ar.lc
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  call void asm sideeffect "", ""()
  %acc.next = add i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 11. Negative: loop containing an EH invoke must NOT convert to br.cloop.
declare i32 @__C_specific_handler(...)

define i64 @neg_invoke_in_loop(ptr nocapture readonly %a, i64 %n) personality ptr @__C_specific_handler {
; WIN-LABEL: .proc .neg_invoke_in_loop
; ELF-LABEL: .proc neg_invoke_in_loop
; CHECK-NOT: br.cloop
; CHECK-NOT: ar.lc
; CHECK:     .endp
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %cont ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %cont ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %r = invoke i64 @ext_step(i64 %v)
          to label %cont unwind label %lpad

cont:
  %acc.next = add i64 %acc, %r
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

lpad:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %cont ], [ -1, %catch ]
  ret i64 %res
}

; 12. Negative: strided pointer loop whose SCEV exit count requires a umax
;     guard and shift must NOT emit br.cloop.
define void @neg_expensive_scev_umax(ptr noalias %dst, ptr noalias readonly %src, ptr readonly %end) {
; WIN-LABEL: .proc .neg_expensive_scev_umax
; ELF-LABEL: .proc neg_expensive_scev_umax
; CHECK-NOT: br.cloop
; CHECK-NOT: ar.lc
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %p = phi ptr [ %src, %entry ], [ %p.next, %loop ]
  %q = phi ptr [ %dst, %entry ], [ %q.next, %loop ]
  %v0 = load volatile i64, ptr %p, align 8
  store volatile i64 %v0, ptr %q, align 8
  %p.next = getelementptr inbounds i8, ptr %p, i64 32
  %q.next = getelementptr inbounds i8, ptr %q, i64 32
  %more = icmp ult ptr %p.next, %end
  br i1 %more, label %loop, label %exit

exit:
  ret void
}

; 13. Single-BB non-volatile sum loop seamlessly upgrades from br.cloop to
;     br.ctop rotating-register software pipelining!
define i64 @swp_br_ctop_upgrade(ptr noalias nocapture readonly %a, i64 %n) {
; WIN-LABEL: .proc .swp_br_ctop_upgrade
; ELF-LABEL: .proc swp_br_ctop_upgrade
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     br.ctop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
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
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  ret i64 %res
}

; 14. Inverted branch polarity in IR layout: latch immediately precedes loop
;     header in IR order, exercising IsInverted == true in
;     combineLoopDecrementBranch().
define i64 @inverted_branch_polarity(ptr nocapture readonly %a, i64 %n) {
; WIN-LABEL: .proc .inverted_branch_polarity
; ELF-LABEL: .proc inverted_branch_polarity
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

latch:
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %latch ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  br label %latch

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %latch ]
  ret i64 %res
}

; 15. 64-bit full-range wraparound loop (2^64 trips): Count wraps to 0 in i64,
;     so Count - 1 = -1 -> mov.i ar.lc = -1 (2^64 - 1 backedges = 2^64 trips).
define i64 @wraparound_u64_trip_count(ptr nocapture readonly %p) {
; WIN-LABEL: .proc .wraparound_u64_trip_count
; ELF-LABEL: .proc wraparound_u64_trip_count
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = -1
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  %i.next = add i64 %i, 1
  %more = icmp ne i64 %i.next, 0
  br i1 %more, label %loop, label %exit

exit:
  ret i64 %acc.next
}

; 16. Sub-64-bit (i16) counter zero-extension path.
define i64 @u16_zext_trip_count(ptr nocapture readonly %a, i16 %n) {
; WIN-LABEL: .proc .u16_zext_trip_count
; ELF-LABEL: .proc u16_zext_trip_count
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     mov.i ar.lc = r{{[0-9]+}}
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %nz = icmp ne i16 %n, 0
  br i1 %nz, label %loop, label %exit

loop:
  %i = phi i16 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %idx = zext i16 %i to i64
  %p = getelementptr inbounds i64, ptr %a, i64 %idx
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  %i.next = add nuw i16 %i, 1
  %more = icmp ne i16 %i.next, %n
  br i1 %more, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 17. Two sibling loops in one function: one br.cloop (with call) + one br.ctop
;     rotating-register SWP sharing one ar.lc save/restore in prologue/epilogue.
define i64 @sibling_cloop_and_ctop(ptr noalias nocapture readonly %a, ptr noalias nocapture readonly %b, i64 %n) {
; WIN-LABEL: .proc .sibling_cloop_and_ctop
; ELF-LABEL: .proc sibling_cloop_and_ctop
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.cloop.
; CHECK:     br.ctop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop1, label %exit

loop1:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop1 ]
  %acc1 = phi i64 [ 0, %entry ], [ %acc1.next, %loop1 ]
  %pa = getelementptr inbounds i64, ptr %a, i64 %i
  %va = load i64, ptr %pa, align 8
  %r = call i64 @ext_step(i64 %va)
  %acc1.next = add i64 %acc1, %r
  %i.next = add nuw nsw i64 %i, 1
  %more1 = icmp slt i64 %i.next, %n
  br i1 %more1, label %loop1, label %loop2

loop2:
  %j = phi i64 [ 0, %loop1 ], [ %j.next, %loop2 ]
  %acc2 = phi i64 [ %acc1.next, %loop1 ], [ %acc2.next, %loop2 ]
  %pb = getelementptr inbounds i64, ptr %b, i64 %j
  %vb = load i64, ptr %pb, align 8
  %acc2.next = add nsw i64 %acc2, %vb
  %j.next = add nuw nsw i64 %j, 1
  %more2 = icmp slt i64 %j.next, %n
  br i1 %more2, label %loop2, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc2.next, %loop2 ]
  ret i64 %res
}

; 18. WinEH per-scope ar.lc preservation: parent has br.cloop (saves/restores
;     ar.lc), while the outlined cleanuppad funclet does NOT touch ar.lc (must
;     NOT emit redundant ar.lc save/restore).
declare i32 @__CxxFrameHandler3(...)
declare void @ext_dtor(ptr)

define i64 @wineh_parent_only_lc(ptr nocapture readonly %a, i64 %n) personality ptr @__CxxFrameHandler3 {
; WIN-LABEL: .proc .wineh_parent_only_lc
; ELF-LABEL: .proc wineh_parent_only_lc
; CHECK:     .save ar.lc, [[LCSAVE:r[0-9]+]]
; CHECK:     mov.i [[LCSAVE]] = ar.lc
; CHECK:     br.cloop.
; CHECK:     mov.i ar.lc = [[LCSAVE]]
; CHECK:     .endp
; WIN-LABEL: .proc
; WIN-NOT:   ar.lc
; WIN:       .endp
entry:
  %obj = alloca i64, align 8
  %r = invoke i64 @ext_step(i64 %n)
          to label %check unwind label %ehcleanup

check:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %check ], [ %i.next, %loop ]
  %acc = phi i64 [ %r, %check ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load volatile i64, ptr %p, align 8
  %acc.next = xor i64 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %i.next, %n
  br i1 %more, label %loop, label %exit

ehcleanup:
  %cp = cleanuppad within none []
  call void @ext_dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

exit:
  %res = phi i64 [ %r, %check ], [ %acc.next, %loop ]
  ret i64 %res
}

; Verify ar.lc save descriptors are emitted in both WinCOFF and ELF unwind info.
; WIN-UNWIND: lc_gr
; ELF-UNWIND: lc_gr
