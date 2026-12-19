; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc | FileCheck %s --check-prefix=X64
; RUN: opt -passes=lower-trapping-eh -mtriple=i686-pc-windows-msvc < %s | llc -mtriple=i686-pc-windows-msvc | FileCheck %s --check-prefix=X86
; RUN: %if aarch64-registered-target %{ opt -passes=lower-trapping-eh -mtriple=aarch64-pc-windows-msvc < %s | llc -mtriple=aarch64-pc-windows-msvc | FileCheck %s --check-prefix=ARM64 %}

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin() nounwind
declare void @llvm.seh.try.end() nounwind
declare void @may_throw()

; 1) A try block containing only an atomicrmw (no LoadInst/StoreInst/CallBase)
;    must still receive an ip2state entry (State 0) and EHFlags = 0 (EHa).
define i32 @atomicrmw_only_try(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; X64-LABEL: atomicrmw_only_try:
; X64:       # EH_LABEL
; X64:       lock xaddl
; X64:       $cppxdata$atomicrmw_only_try:
; X64:       .long 0 # EHFlags
; X64:       $ip2state$atomicrmw_only_try:
; X64:       .long 0 # ToState
; X64:       .long -1 # ToState
;
; X86-LABEL: _atomicrmw_only_try:
; X86-NOT:   nop
; X86:       lock xaddl
;
; ARM64-LABEL: atomicrmw_only_try:
; ARM64-NOT:   nop
; ARM64:       $cppxdata$atomicrmw_only_try:
; ARM64:       .word 0 // EHFlags
; ARM64:       $ip2state$atomicrmw_only_try:
; ARM64:       .word 0 // ToState
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  %v = atomicrmw add ptr %p, i32 1 seq_cst
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %done

done:
  %res = phi i32 [ %v, %try ], [ -1, %catch ]
  ret i32 %res
}

; 2) SelectOptimize must not sink a potentially-faulting fdiv out of a try block
;    into a post-try select.false.sink block.
define double @fdiv_select_in_try(double %a, double %b, i1 %c) #0 personality ptr @__CxxFrameHandler3 {
; X64-LABEL: fdiv_select_in_try:
; X64:       # EH_LABEL
; X64:       divsd
; X64:       # EH_LABEL
; X64:       $ip2state$fdiv_select_in_try:
; X64:       .long 0 # ToState
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  %d = fdiv double %a, %b
  invoke void @llvm.seh.try.end()
          to label %after unwind label %catch.dispatch

after:
  %sel = select i1 %c, double %d, double 0.0
  br label %done

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %done

done:
  %res = phi double [ %sel, %after ], [ -999.0, %catch ]
  ret double %res
}

; 3) An invoke followed by a faulting load in the same try block must keep the
;    outer block EndLabel active so the post-invoke load remains in State 0.
define i32 @invoke_then_fault(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; X64-LABEL: invoke_then_fault:
; X64:       callq may_throw
; X64:       movl (%{{.*}}), %{{.*}}
; X64:       $ip2state$invoke_then_fault:
; X64:       .long 0 # ToState
; X64:       .long -1 # ToState
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  invoke void @may_throw()
          to label %after_call unwind label %catch.dispatch

after_call:
  %v = load i32, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %done

done:
  %res = phi i32 [ %v, %after_call ], [ -1, %catch ]
  ret i32 %res
}

; 4) Empty inline asm right before a trapping load must be skipped by
;    AsmPrinter so x86_64 still emits the leading nop after EH_LABEL.
define i32 @empty_asm_before_load(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; X64-LABEL: empty_asm_before_load:
; X64:       # EH_LABEL
; X64-NEXT:  nop
; X64:       movl (%rcx),
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  call void asm sideeffect "", ""() nounwind
  %v = load i32, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %done

done:
  %res = phi i32 [ %v, %try ], [ -1, %catch ]
  ret i32 %res
}

; 5) MachineScheduler and DAGCombiner must not reorder a potentially faulting
;    load above a preceding store even when the pointers are noalias.
define i32 @sched_noalias_store_before_load(ptr noalias %out, ptr noalias %p) #0 personality ptr @__CxxFrameHandler3 {
; X64-LABEL: sched_noalias_store_before_load:
; X64:       movl %{{.*}}, (%{{.*}})
; X64-NEXT:  addl {{.*}}(%{{.*}}), %{{.*}}
entry:
  store i32 0, ptr %out, align 4
  invoke void @llvm.seh.try.begin()
          to label %loop unwind label %catch.dispatch

loop:
  %iv = phi i64 [ 0, %entry ], [ %iv.next, %loop ]
  %sum = phi i32 [ 0, %entry ], [ %sum.next, %loop ]
  %iv.next = add nuw nsw i64 %iv, 1
  %next = trunc i64 %iv.next to i32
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
  %got = load i32, ptr %out, align 4
  catchret from %cp to label %done

done:
  %res = phi i32 [ %sum.next, %exit ], [ %got, %catch ]
  ret i32 %res
}

attributes #0 = { "async-exceptions" }
