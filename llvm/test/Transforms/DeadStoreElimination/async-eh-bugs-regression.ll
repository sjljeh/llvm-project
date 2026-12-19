; RUN: opt -S -passes='lower-trapping-eh,early-cse<memssa>,dse' < %s | FileCheck %s --check-prefix=DSE
; RUN: opt -S -passes='lower-trapping-eh,gvn' < %s | FileCheck %s --check-prefix=GVN
; RUN: opt -S -passes='lower-trapping-eh,jump-threading' < %s | FileCheck %s --check-prefix=JT

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin() nounwind
declare void @llvm.seh.try.end() nounwind
declare void @use_i32(i32) nounwind

; DSE must record MemoryUse faulting loads in
; ThrowingBlocks so stores to EH-observable allocas before a faulting load are
; NOT eliminated when running under early-cse<memssa>,dse.
define i32 @dse_bug10_memoryuse_load_barrier(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; DSE-LABEL: define i32 @dse_bug10_memoryuse_load_barrier(
; DSE:         store volatile i32 1, ptr %obs
; DSE:         %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; DSE:         store volatile i32 2, ptr %obs
entry:
  %obs = alloca i32, align 4
  store i32 0, ptr %obs, align 4
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  store i32 1, ptr %obs, align 4
  %v = load i32, ptr %p, align 4
  store i32 2, ptr %obs, align 4
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %ov = load i32, ptr %obs, align 4
  catchret from %cp to label %done

done:
  %res = phi i32 [ %v, %try ], [ %ov, %catch ]
  ret i32 %res
}

; DSE storeIsNoop must not delete a writeback store
; (load P; store V, P) under async EH because P may be PAGE_READONLY.
define void @dse_bug11_store_is_noop_readonly(ptr %p) #0 {
; DSE-LABEL: define void @dse_bug11_store_is_noop_readonly(
; DSE:         %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; DSE-NEXT:    call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
  %v = load i32, ptr %p, align 4
  store i32 %v, ptr %p, align 4
  ret void
}

; DSE eliminateRedundantStoresViaDominatingConditions
; must not delete a store implied by a dominating load comparison because the
; pointer may be PAGE_READONLY and the store itself raises an access violation.
define void @dse_bug11_dom_cond_readonly(ptr %p) #0 {
; DSE-LABEL: define void @dse_bug11_dom_cond_readonly(
; DSE:       then:
; DSE-NEXT:    call void @llvm.trapping.store.i32.p0(i32 42, ptr align 4 %p)
entry:
  %v = load i32, ptr %p, align 4
  %cmp = icmp eq i32 %v, 42
  br i1 %cmp, label %then, label %exit

then:
  store i32 42, ptr %p, align 4
  br label %exit

exit:
  ret void
}

; CleanupPad under async EH must act as a MemorySSA
; barrier so EarlyCSE<memssa> and GVN do not forward pre-try stores past a
; cleanuppad when a faulting instruction inside the try scope updated %obs.
define void @bug12_cleanuppad_memory_barrier(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; DSE-LABEL: define void @bug12_cleanuppad_memory_barrier(
; DSE:       ehcleanup:
; DSE-NEXT:    %cp = cleanuppad within none []
; DSE-NEXT:    %ov = load volatile i32, ptr %obs, align 4
; DSE-NEXT:    call void @use_i32(i32 %ov)
; GVN-LABEL: define void @bug12_cleanuppad_memory_barrier(
; GVN:       ehcleanup:
; GVN-NEXT:    %cp = cleanuppad within none []
; GVN-NEXT:    %ov = load volatile i32, ptr %obs, align 4
; GVN-NEXT:    call void @use_i32(i32 %ov)
entry:
  %obs = alloca i32, align 4
  store i32 0, ptr %obs, align 4
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %ehcleanup

try:
  store i32 1, ptr %obs, align 4
  %v = load i32, ptr %p, align 4
  call void @use_i32(i32 %v)
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  %ov = load i32, ptr %obs, align 4
  call void @use_i32(i32 %ov) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

exit:
  ret void
}

; Regression for JumpThreading Load-PRE: must not hoist a potentially faulting
; load into an unavailable predecessor above an earlier store in LoadBB.
define i32 @jt_no_hoist_faulting_load_above_store(ptr %p, ptr %out, i1 %c) #0 {
; JT-LABEL: define i32 @jt_no_hoist_faulting_load_above_store(
; JT:       merge:
; JT:         call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %out)
; JT:         %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
entry:
  br i1 %c, label %left, label %right

left:
  %v1 = load i32, ptr %p, align 4
  call void @use_i32(i32 %v1)
  br label %merge

right:
  br label %merge

merge:
  store i32 1, ptr %out, align 4
  %v2 = load i32, ptr %p, align 4
  ret i32 %v2
}

attributes #0 = { "async-exceptions" }
