; RUN: opt -passes='lower-trapping-eh,gvn' -S < %s | FileCheck %s

; GVN::performLoopLoadPRE must NOT hoist a potentially-faulting
; load from a loop header into the preheader above an observable store.

declare void @clobber() nofree

define i32 @test_gvn_loop_load_pre(ptr %p, ptr noalias %stage, i1 %flag, i32 %n) "async-exceptions" {
entry:
  %x = alloca i32, align 4
  store i32 0, ptr %x, align 4
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  store i32 1, ptr %x, align 4
  %v = load i32, ptr %p, align 4
  br i1 %flag, label %do_clobber, label %latch

do_clobber:
  call void @clobber()
  br label %latch

latch:
  store i32 %v, ptr %stage, align 4
  %next = add i32 %i, 1
  %done = icmp eq i32 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %r = load i32, ptr %x, align 4
  ret i32 %r
}

; CHECK-LABEL: define i32 @test_gvn_loop_load_pre(
; CHECK: entry:
; CHECK-NOT: llvm.trapping.load
; CHECK: loop:
; CHECK: store i32 1, ptr %x
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
