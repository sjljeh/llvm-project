; RUN: opt -S -passes='lower-trapping-eh,function(sroa,early-cse,dse,gvn,loop-mssa(licm),sink)' < %s | FileCheck %s
; RUN: opt -S -passes='lower-trapping-eh,function(mem2reg,early-cse,dse,gvn,loop-mssa(licm),sink)' < %s | FileCheck %s
; RUN: opt -S -passes='lower-trapping-eh,function(loop-vectorize,slp-vectorizer)' < %s | FileCheck %s --check-prefix=VEC

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin() nounwind
declare void @llvm.seh.try.end() nounwind

; Verify that under "async-exceptions":
;  1) SROA keeps handler-observable alloca %obs in memory, while promoting
;     non-handler-observed alloca %reg to registers.
;  2) DSE and EarlyCSE do not drop `store i32 1, ptr %obs` before faulting load.
;  3) GVN does not forward pre-try `store i32 0, ptr %obs` into %catch.
define i32 @sroa_dse_earlycse_gvn(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @sroa_dse_earlycse_gvn(
; CHECK:       %obs = alloca i32, align 4
; CHECK-NOT:   %reg = alloca
; CHECK:       store volatile i32 0, ptr %obs
; CHECK:       invoke void @llvm.seh.try.begin()
; CHECK:       store volatile i32 1, ptr %obs
; CHECK:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK:       store volatile i32 2, ptr %obs
; CHECK:       catch:
; CHECK:       load volatile i32, ptr %obs
; CHECK:       catchret from %cp to label %done
entry:
  %obs = alloca i32, align 4
  %reg = alloca i32, align 4
  store i32 0, ptr %obs, align 4
  store i32 10, ptr %reg, align 4
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  store i32 1, ptr %obs, align 4
  %lv = load i32, ptr %p, align 4
  %rv = load i32, ptr %reg, align 4
  %sum = add i32 %lv, %rv
  store i32 %sum, ptr %reg, align 4
  store i32 2, ptr %obs, align 4
  invoke void @llvm.seh.try.end()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  %out = load i32, ptr %reg, align 4
  br label %done

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  %v = load i32, ptr %obs, align 4
  catchret from %cp to label %done

done:
  %res = phi i32 [ %out, %try.cont ], [ %v, %catch ]
  ret i32 %res
}

; Verify that LICM neither hoists a faulting load out of a try-loop nor sinks a
; store to a handler-observable alloca out of the loop past the faulting load.
define i32 @licm_async_loop(ptr %p, i32 %n) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @licm_async_loop(
; CHECK:       invoke void @llvm.seh.try.begin()
; CHECK:       loop:
; CHECK:       store volatile i32 %next, ptr %cnt
; CHECK:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK:       catch:
; CHECK:       load volatile i32, ptr %cnt
entry:
  %cnt = alloca i32, align 4
  store i32 0, ptr %cnt, align 4
  invoke void @llvm.seh.try.begin()
          to label %preheader unwind label %catch.dispatch

preheader:
  %c0 = icmp sgt i32 %n, 0
  br i1 %c0, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %preheader ], [ %next, %loop ]
  %acc = phi i32 [ 0, %preheader ], [ %acc2, %loop ]
  %next = add i32 %i, 1
  store i32 %next, ptr %cnt, align 4
  %val = load i32, ptr %p, align 4
  %acc2 = add i32 %acc, %val
  %cond = icmp slt i32 %next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %final = phi i32 [ 0, %preheader ], [ %acc2, %loop ]
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  %cval = load i32, ptr %cnt, align 4
  catchret from %cp to label %done

done:
  %r = phi i32 [ %final, %exit ], [ %cval, %catch ]
  ret i32 %r
}

; Verify that Sink does not sink a potentially faulting fdiv out of a try scope.
define double @sink_fdiv_try(double %a, double %b, i1 %c) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define double @sink_fdiv_try(
; CHECK:       {{^}}try:
; CHECK-NEXT:  %d = call double @llvm.experimental.constrained.fdiv.f64(double %a, double %b, metadata !"round.dynamic", metadata !"fpexcept.strict")
; CHECK-NEXT:  invoke void @llvm.seh.try.end()
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  %d = fdiv double %a, %b
  invoke void @llvm.seh.try.end()
          to label %after unwind label %catch.dispatch

after:
  br i1 %c, label %use, label %done

use:
  br label %done

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %done

done:
  %res = phi double [ 0.0, %after ], [ %d, %use ], [ -1.0, %catch ]
  ret double %res
}

; Verify that an alloca whose address escapes into another pointer (%px = &%y)
; is still treated as observable on async unwind so LICM cannot sink stores to
; %y out of the loop past a faulting load, and LoopVectorize does not vectorize
; a loop with potentially faulting memory accesses under "async-exceptions".
define i32 @licm_escaped_alloca_and_lv(ptr noalias %p, ptr noalias %out) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @licm_escaped_alloca_and_lv(
; CHECK:       loop:
; CHECK:       store volatile i32 %next, ptr %y
; CHECK:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %gep)
; CHECK:       catch:
; CHECK:       load volatile ptr, ptr %px
;
; VEC-LABEL: define i32 @licm_escaped_alloca_and_lv(
; VEC-NOT:   vector.body
; VEC-NOT:   load <
; VEC:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %gep)
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %px = alloca ptr, align 8
  store i32 0, ptr %x, align 4
  store i32 0, ptr %y, align 4
  store ptr %x, ptr %px, align 8
  invoke void @llvm.seh.try.begin()
          to label %preheader unwind label %catch.dispatch

preheader:
  store ptr %y, ptr %px, align 8
  br label %loop

loop:
  %iv = phi i64 [ 0, %preheader ], [ %iv.next, %loop ]
  %sum = phi i32 [ 0, %preheader ], [ %sum.next, %loop ]
  %iv.next = add nuw nsw i64 %iv, 1
  %next = trunc i64 %iv.next to i32
  store i32 %next, ptr %y, align 4
  store i32 %next, ptr %out, align 4
  %gep = getelementptr inbounds i32, ptr %p, i64 %iv
  %val = load i32, ptr %gep, align 4
  %sum.next = add i32 %sum, %val
  %cond = icmp ne i64 %iv.next, 4
  br i1 %cond, label %loop, label %exit

exit:
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  %ptr = load ptr, ptr %px, align 8
  %got = load i32, ptr %ptr, align 4
  catchret from %cp to label %done

done:
  %res = phi i32 [ %sum.next, %exit ], [ %got, %catch ]
  ret i32 %res
}

attributes #0 = { "async-exceptions" }
