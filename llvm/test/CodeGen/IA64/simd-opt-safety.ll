; RUN: opt -mtriple=ia64-pc-windows-msvc -passes=ia64-simd-opt -S < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -O3 -verify-machineinstrs < %s > /dev/null

; 1. Regression test for heap UAF when MulOp0 == MulOp1 (sum of squares).
define i32 @sum_of_squares_v4i16(ptr readonly %a, i64 %n) {
; CHECK-LABEL: define i32 @sum_of_squares_v4i16(
; CHECK: ia64.pmpy.r = mul nsw <2 x i32>
; CHECK: ia64.pmpy.l = mul nsw <2 x i32>
; CHECK: call i32 @llvm.vector.reduce.add.v2i32
entry:
  %cmp = icmp sgt i64 %n, 0
  br i1 %cmp, label %preheader, label %exit

preheader:
  br label %loop

loop:
  %iv = phi i64 [ 0, %preheader ], [ %iv.next, %loop ]
  %acc = phi <4 x i32> [ zeroinitializer, %preheader ], [ %add, %loop ]
  %gep = getelementptr inbounds <4 x i16>, ptr %a, i64 %iv
  %v = load <4 x i16>, ptr %gep, align 2
  %se = sext <4 x i16> %v to <4 x i32>
  %sq = mul nsw <4 x i32> %se, %se
  %add = add <4 x i32> %acc, %sq
  %iv.next = add nuw nsw i64 %iv, 1
  %ec = icmp eq i64 %iv.next, %n
  br i1 %ec, label %exit.lcssa, label %loop

exit.lcssa:
  %lcssa = phi <4 x i32> [ %add, %loop ]
  %red = call i32 @llvm.vector.reduce.add.v4i32(<4 x i32> %lcssa)
  br label %exit

exit:
  %res = phi i32 [ 0, %entry ], [ %red, %exit.lcssa ]
  ret i32 %res
}

; 2. LCSSA PHI in an indirect exit block whose incoming block is %exit1 (not %loop).
define i32 @non_latch_lcssa_exit(ptr readonly align 8 %a, ptr readonly align 8 %b, i64 %n) {
; CHECK-LABEL: define i32 @non_latch_lcssa_exit(
; CHECK-LABEL: exit2:
; CHECK: phi <2 x i32> [ %ia64.padd.even, %exit1 ]
; CHECK: phi <2 x i32> [ %ia64.padd.odd, %exit1 ]
entry:
  br label %loop

loop:
  %iv = phi i64 [ 0, %entry ], [ %iv.next, %loop ]
  %acc = phi <4 x i32> [ zeroinitializer, %entry ], [ %add, %loop ]
  %pa = getelementptr inbounds <4 x i16>, ptr %a, i64 %iv
  %pb = getelementptr inbounds <4 x i16>, ptr %b, i64 %iv
  %va = load <4 x i16>, ptr %pa, align 8
  %vb = load <4 x i16>, ptr %pb, align 8
  %sa = sext <4 x i16> %va to <4 x i32>
  %sb = sext <4 x i16> %vb to <4 x i32>
  %m = mul nsw <4 x i32> %sa, %sb
  %add = add <4 x i32> %acc, %m
  %iv.next = add nuw nsw i64 %iv, 1
  %ec = icmp eq i64 %iv.next, %n
  br i1 %ec, label %exit1, label %loop

exit1:
  br label %exit2

exit2:
  %lcssa = phi <4 x i32> [ %add, %exit1 ]
  %red = call i32 @llvm.vector.reduce.add.v4i32(<4 x i32> %lcssa)
  ret i32 %red
}

; 3. Loop-defined value used by BOTH an exit PHI and a direct non-PHI external use.
define i32 @mixed_exit_phi_and_direct_use(ptr readonly %p, i64 %n) {
; CHECK-LABEL: define i32 @mixed_exit_phi_and_direct_use(
; CHECK-LABEL: exit:
; CHECK: %exit.phi = phi <2 x i32> [ %add, %loop ], [ %add.unaligned, %loop.unaligned ]
; CHECK: %red = call i32 @llvm.vector.reduce.add.v2i32(<2 x i32> %exit.phi)
entry:
  br label %loop

loop:
  %iv = phi i64 [ 0, %entry ], [ %iv.next, %loop ]
  %acc = phi <2 x i32> [ zeroinitializer, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds <2 x i32>, ptr %p, i64 %iv
  %v = load <2 x i32>, ptr %gep, align 2
  %add = add <2 x i32> %acc, %v
  %iv.next = add nuw nsw i64 %iv, 1
  %ec = icmp eq i64 %iv.next, %n
  br i1 %ec, label %exit, label %loop

exit:
  %exit.phi = phi <2 x i32> [ %add, %loop ]
  %red = call i32 @llvm.vector.reduce.add.v2i32(<2 x i32> %add)
  %elt = extractelement <2 x i32> %exit.phi, i64 0
  %out = add i32 %red, %elt
  ret i32 %out
}

; 4. Do NOT clone a loop containing inline asm (may define assembly labels).
define i32 @no_clone_inline_asm(ptr readonly %p, i64 %n) {
; CHECK-LABEL: define i32 @no_clone_inline_asm(
; CHECK-NOT: .unaligned
entry:
  br label %loop

loop:
  %iv = phi i64 [ 0, %entry ], [ %iv.next, %loop ]
  %acc = phi <2 x i32> [ zeroinitializer, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds <2 x i32>, ptr %p, i64 %iv
  %v = load <2 x i32>, ptr %gep, align 2
  call void asm sideeffect "ia64_unique_lbl:\0A\09nop 0", ""()
  %add = add <2 x i32> %acc, %v
  %iv.next = add nuw nsw i64 %iv, 1
  %ec = icmp eq i64 %iv.next, %n
  br i1 %ec, label %exit, label %loop

exit:
  %lcssa = phi <2 x i32> [ %add, %loop ]
  %red = call i32 @llvm.vector.reduce.add.v2i32(<2 x i32> %lcssa)
  ret i32 %red
}

declare i32 @llvm.vector.reduce.add.v4i32(<4 x i32>)
declare i32 @llvm.vector.reduce.add.v2i32(<2 x i32>)
