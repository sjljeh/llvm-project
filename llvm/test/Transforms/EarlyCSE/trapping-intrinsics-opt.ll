; RUN: opt -passes=early-cse -S %s | FileCheck %s
; RUN: opt -passes='early-cse<memssa>' -S %s | FileCheck %s

declare i32 @llvm.trapping.load.i32.p0(ptr)
declare void @llvm.trapping.store.i32.p0(i32, ptr)
declare i32 @llvm.trapping.sdiv.i32(i32, i32)
declare void @clobber()

; Dominated redundant trapping.load is eliminated (while keeping the first load).
define i32 @cse_dominated_trapping_load(ptr %p, i1 %cond) {
; CHECK-LABEL: define i32 @cse_dominated_trapping_load(
; CHECK: %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK-NOT: @llvm.trapping.load
; CHECK: %sum = add i32 %a, %a
  %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  br i1 %cond, label %then, label %else
then:
  %b = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %sum = add i32 %a, %b
  ret i32 %sum
else:
  ret i32 42
}

; Store-to-load forwarding from trapping.store to dominated trapping.load.
define i32 @forward_trapping_store_to_load(ptr %p, i32 %v) {
; CHECK-LABEL: define i32 @forward_trapping_store_to_load(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
; CHECK-NOT: @llvm.trapping.load
; CHECK: ret i32 %v
  call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
  %x = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  ret i32 %x
}

; Negative: do NOT CSE across a memory-writing clobber.
define i32 @no_cse_across_clobber(ptr %p) {
; CHECK-LABEL: define i32 @no_cse_across_clobber(
; CHECK: %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: call void @clobber()
; CHECK: %b = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  call void @clobber()
  %b = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %sum = add i32 %a, %b
  ret i32 %sum
}

; Negative: do NOT CSE stricter-aligned load (align 8) to weaker-aligned load (align 4).
define i32 @no_cse_stricter_align(ptr %p) {
; CHECK-LABEL: define i32 @no_cse_stricter_align(
; CHECK: %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: %b = call i32 @llvm.trapping.load.i32.p0(ptr align 8 %p)
  %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %b = call i32 @llvm.trapping.load.i32.p0(ptr align 8 %p)
  %sum = add i32 %a, %b
  ret i32 %sum
}

; Dominated redundant trapping.sdiv is CSE'd even across a memory clobber.
define i32 @cse_trapping_sdiv_across_clobber(i32 %a, i32 %b) {
; CHECK-LABEL: define i32 @cse_trapping_sdiv_across_clobber(
; CHECK: %q1 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; CHECK: call void @clobber()
; CHECK-NOT: @llvm.trapping.sdiv
; CHECK: %sum = add i32 %q1, %q1
  %q1 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
  call void @clobber()
  %q2 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
  %sum = add i32 %q1, %q2
  ret i32 %sum
}

; Negative: writeback trapping.store (*p = *p) MUST NOT be eliminated (read-only memory!).
define void @no_writeback_dse_trapping_store(ptr %p) {
; CHECK-LABEL: define void @no_writeback_dse_trapping_store(
; CHECK: %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
  %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
  ret void
}

declare i32 @__CxxFrameHandler3(...)
declare i32 @__gxx_personality_v0(...)

; Negative: do NOT CSE trapping.load across an unwind edge into a cleanuppad
; (a Phase-1 SEH filter may have modified *p before the handler runs).
define i32 @no_cse_into_cleanuppad(ptr %p, i32 %a, i32 %b) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @no_cse_into_cleanuppad(
; CHECK: %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; CHECK: cleanup:
; CHECK: %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
entry:
  %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %q = invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
      to label %cont unwind label %cleanup
cont:
  %r = add i32 %v1, %q
  ret i32 %r
cleanup:
  %cp = cleanuppad within none []
  %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  store i32 %v2, ptr %p, align 4
  cleanupret from %cp unwind to caller
}

; Negative: do NOT CSE trapping.load across an unwind edge into a landingpad
; or across a merge reachable from a landingpad.
define i32 @no_cse_into_or_through_landingpad(ptr %p, i32 %a, i32 %b) personality ptr @__gxx_personality_v0 {
; CHECK-LABEL: define i32 @no_cse_into_or_through_landingpad(
; CHECK: %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; CHECK: lpad:
; CHECK: %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: merge:
; CHECK: %v3 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
entry:
  %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %q = invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
      to label %merge unwind label %lpad
lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  br label %merge
merge:
  %acc = phi i32 [ %q, %entry ], [ %v2, %lpad ]
  %v3 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %sum = add i32 %acc, %v3
  %out = add i32 %sum, %v1
  ret i32 %out
}
