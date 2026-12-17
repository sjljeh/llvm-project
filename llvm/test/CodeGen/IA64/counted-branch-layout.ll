; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s

; Block placement can make the counted branch's destination its layout
; successor. Branch analysis must remain consistent across that change, and
; generic branch folding must preserve the ar.lc update.
; CHECK-LABEL: .counted_loop:
; CHECK: mov.i ar.lc
; CHECK: br.cloop
define i32 @counted_loop(i32 %a, i32 %b, i32 %n) nounwind {
entry:
  %positive = icmp sgt i32 %n, 0
  br i1 %positive, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  %acc = phi i32 [ 0, %entry ], [ %next, %latch ]
  %nonzero = icmp ne i32 %b, 0
  br i1 %nonzero, label %divide, label %latch

divide:
  %q = sdiv i32 %a, %b
  %sum = add i32 %acc, %q
  br label %latch

latch:
  %next = phi i32 [ %acc, %loop ], [ %sum, %divide ]
  %inc = add nuw nsw i32 %i, 1
  %again = icmp slt i32 %inc, %n
  br i1 %again, label %loop, label %exit

exit:
  %result = phi i32 [ 0, %entry ], [ %next, %latch ]
  ret i32 %result
}
