; RUN: opt -passes=gvn -S %s | FileCheck %s

declare i32 @llvm.trapping.load.i32.p0(ptr)
declare void @llvm.trapping.store.i32.p0(i32, ptr)
declare i32 @llvm.trapping.sdiv.i32(i32, i32)
declare void @clobber()

; GVN CSEs trapping.load using value-numbered GEP equivalence (if i == j).
define i32 @gvn_trapping_load_gep_eq(ptr %base, i64 %i, i64 %j) {
; CHECK-LABEL: define i32 @gvn_trapping_load_gep_eq(
; CHECK: %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p1)
; CHECK-NOT: @llvm.trapping.load
; CHECK: %sum = add i32 %a, %a
  %eq = icmp eq i64 %i, %j
  br i1 %eq, label %same, label %diff
same:
  %p1 = getelementptr i32, ptr %base, i64 %i
  %p2 = getelementptr i32, ptr %base, i64 %j
  %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p1)
  %b = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p2)
  %sum = add i32 %a, %b
  ret i32 %sum
diff:
  ret i32 0
}

; GVN forwards trapping.store to dominated trapping.load across single-pred edge.
define i32 @gvn_trapping_store_to_load(ptr %p, i32 %v, i1 %cond) {
; CHECK-LABEL: define i32 @gvn_trapping_store_to_load(
; CHECK: call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
; CHECK-NOT: @llvm.trapping.load
; CHECK: ret i32 %v
  call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
  br i1 %cond, label %then, label %else
then:
  %x = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  ret i32 %x
else:
  ret i32 0
}

; GVN CSEs trapping.sdiv using value-numbered operand equality (if b == c).
define i32 @gvn_trapping_sdiv_eq(i32 %a, i32 %b, i32 %c) {
; CHECK-LABEL: define i32 @gvn_trapping_sdiv_eq(
; CHECK: %q1 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; CHECK: call void @clobber()
; CHECK-NOT: @llvm.trapping.sdiv
; CHECK: %sum = add i32 %q1, %q1
  %eq = icmp eq i32 %b, %c
  br i1 %eq, label %same, label %diff
same:
  %q1 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
  call void @clobber()
  %q2 = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %c)
  %sum = add i32 %q1, %q2
  ret i32 %sum
diff:
  ret i32 0
}

; Negative: GVN must NOT hoist trapping.load via PRE or drop stricter-align load.
define i32 @gvn_no_stricter_align_cse(ptr %p) {
; CHECK-LABEL: define i32 @gvn_no_stricter_align_cse(
; CHECK: %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: %b = call i32 @llvm.trapping.load.i32.p0(ptr align 8 %p)
  %a = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %b = call i32 @llvm.trapping.load.i32.p0(ptr align 8 %p)
  %sum = add i32 %a, %b
  ret i32 %sum
}

declare i32 @__CxxFrameHandler3(...)
declare i32 @__gxx_personality_v0(...)

; Negative: GVN must NOT CSE trapping.load across an unwind edge into an EHPad.
define i32 @gvn_no_cse_into_cleanuppad(ptr %p, i32 %a, i32 %b) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @gvn_no_cse_into_cleanuppad(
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

define i32 @gvn_no_cse_into_landingpad(ptr %p, i32 %a, i32 %b) personality ptr @__gxx_personality_v0 {
; CHECK-LABEL: define i32 @gvn_no_cse_into_landingpad(
; CHECK: %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK: invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; CHECK: lpad:
; CHECK: %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
entry:
  %v1 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %q = invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
      to label %cont unwind label %lpad
cont:
  %r = add i32 %v1, %q
  ret i32 %r
lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  %v2 = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  %sum = add i32 %v1, %v2
  ret i32 %sum
}
