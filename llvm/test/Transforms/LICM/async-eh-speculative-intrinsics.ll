; RUN: opt -S -passes='lower-trapping-eh,function(loop-mssa(licm))' < %s | FileCheck %s

declare i32 @llvm.ctpop.i32(i32)
declare i32 @llvm.bswap.i32(i32)
declare i32 @llvm.smax.i32(i32, i32)
declare i32 @llvm.fshl.i32(i32, i32, i32)
declare i32 @llvm.sadd.sat.i32(i32, i32)
declare double @llvm.sqrt.f64(double)
declare double @llvm.fma.f64(double, double, double)
declare { double, i32 } @llvm.frexp.f64.i32(double)
declare i32 @llvm.sdiv.fix.i32(i32, i32, i32)
declare void @sink(i32, double, double, i32)

; Pure, speculatable, non-target, non-FP intrinsics cannot hardware-fault under
; asynchronous EH (/EHa), so LICM can speculatively hoist them out of a
; conditional block inside a loop. Floating-point intrinsics (including those
; returning FP values inside a struct) and non-speculatable fixed-point division
; must remain inside the conditional block.
define void @test_eha_speculative_intrinsics(i32 %n, i32 %x, i32 %y, double %d, i1 %cond) "async-exceptions" {
; CHECK-LABEL: define void @test_eha_speculative_intrinsics(
; CHECK-LABEL: entry:
; CHECK-DAG:     %pop = call i32 @llvm.ctpop.i32(i32 %x)
; CHECK-DAG:     %swp = call i32 @llvm.bswap.i32(i32 %pop)
; CHECK-DAG:     %mx = call i32 @llvm.smax.i32(i32 %swp, i32 42)
; CHECK-DAG:     %shl = call i32 @llvm.fshl.i32(i32 %mx, i32 %y, i32 5)
; CHECK-DAG:     %sat = call i32 @llvm.sadd.sat.i32(i32 %shl, i32 %y)
; CHECK:         br label %loop
; CHECK-LABEL: then:
; CHECK-DAG:     %sq = call double @llvm.experimental.constrained.sqrt.f64(double %d, metadata !"round.dynamic", metadata !"fpexcept.strict")
; CHECK-DAG:     %fm = call double @llvm.experimental.constrained.fma.f64(double %sq, double %d, double 1.000000e+00, metadata !"round.dynamic", metadata !"fpexcept.strict")
; CHECK-DAG:     %dv = call i32 @llvm.sdiv.fix.i32(i32 %x, i32 %y, i32 1)
; CHECK:         call void @sink(
entry:
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  br i1 %cond, label %then, label %latch

then:
  %pop = call i32 @llvm.ctpop.i32(i32 %x)
  %swp = call i32 @llvm.bswap.i32(i32 %pop)
  %mx = call i32 @llvm.smax.i32(i32 %swp, i32 42)
  %shl = call i32 @llvm.fshl.i32(i32 %mx, i32 %y, i32 5)
  %sat = call i32 @llvm.sadd.sat.i32(i32 %shl, i32 %y)
  %sq = call double @llvm.sqrt.f64(double %d)
  %fm = call double @llvm.fma.f64(double %sq, double %d, double 1.0)
  %fx = call { double, i32 } @llvm.frexp.f64.i32(double %d)
  %fxv = extractvalue { double, i32 } %fx, 0
  %dv = call i32 @llvm.sdiv.fix.i32(i32 %x, i32 %y, i32 1)
  %sum = add i32 %sat, %dv
  call void @sink(i32 %sum, double %fm, double %fxv, i32 %i)
  br label %latch

latch:
  %next = add nuw i32 %i, 1
  %cmp = icmp slt i32 %next, %n
  br i1 %cmp, label %loop, label %exit

exit:
  ret void
}

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @may_fault(ptr)

; Under asynchronous EH (/EHa), LICM store promotion uses on-demand
; isNotVisibleOnUnwind: %obs is read in the catch handler so its store must
; stay in the loop, while %local is never used in any EH-reachable block so
; its store can still be promoted to the loop exit.
define i32 @test_eha_store_promotion(i32 %n, ptr %p) "async-exceptions" personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @test_eha_store_promotion(
; CHECK-LABEL: loop:
; CHECK:         store volatile i32 %o1, ptr %obs
; CHECK-NOT:     store i32 %l1, ptr %local
; CHECK:         call void @may_fault(ptr %p)
; CHECK-LABEL: loop.exit:
; CHECK:         store i32 %l1.lcssa, ptr %local
entry:
  %obs = alloca i32, align 4
  %local = alloca i32, align 4
  store i32 0, ptr %obs, align 4
  store i32 0, ptr %local, align 4
  invoke void @llvm.seh.try.begin()
          to label %loop unwind label %catch.dispatch

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %loop ]
  %o = load i32, ptr %obs, align 4
  %o1 = add i32 %o, 1
  store i32 %o1, ptr %obs, align 4
  %l = load i32, ptr %local, align 4
  %l1 = add i32 %l, 1
  store i32 %l1, ptr %local, align 4
  call void @may_fault(ptr %p)
  %next = add nuw i32 %i, 1
  %cmp = icmp slt i32 %next, %n
  br i1 %cmp, label %loop, label %loop.exit

loop.exit:
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %ov = load i32, ptr %obs, align 4
  catchret from %cp to label %ret.caught

ret.caught:
  ret i32 %ov

exit:
  %lv = load i32, ptr %local, align 4
  ret i32 %lv
}
