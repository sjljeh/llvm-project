; RUN: opt -mtriple=thumbv7-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=thumbv7-pc-windows-msvc -O2 | FileCheck %s

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin() nounwind
declare void @llvm.seh.try.end() nounwind

; Verify on Windows ARM32 that ARMLoadStoreOptimizer (pre-RA & post-RA) does
; not merge loads/stores into ldm/stm/ldrd/strd under "async-exceptions".

define i32 @arm32_async_interleaved(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: arm32_async_interleaved:
; CHECK:       .seh_endprologue
; CHECK-NOT:   ldm
; CHECK-NOT:   ldrd
; CHECK-NOT:   strd
; CHECK:       .seh_startepilogue
entry:
  %arr = alloca [4 x i32], align 4
  %p0 = getelementptr inbounds [4 x i32], ptr %arr, i32 0, i32 0
  %p1 = getelementptr inbounds [4 x i32], ptr %arr, i32 0, i32 1
  %p2 = getelementptr inbounds [4 x i32], ptr %arr, i32 0, i32 2
  %p3 = getelementptr inbounds [4 x i32], ptr %arr, i32 0, i32 3
  store i32 0, ptr %p0, align 4
  store i32 0, ptr %p1, align 4
  store i32 0, ptr %p2, align 4
  store i32 0, ptr %p3, align 4
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  store i32 1, ptr %p0, align 4
  %v0 = load i32, ptr %p, align 4
  store i32 2, ptr %p1, align 4
  %q1 = getelementptr inbounds i32, ptr %p, i32 1
  %v1 = load i32, ptr %q1, align 4
  store i32 3, ptr %p2, align 4
  %q2 = getelementptr inbounds i32, ptr %p, i32 2
  %v2 = load i32, ptr %q2, align 4
  store i32 4, ptr %p3, align 4
  %q3 = getelementptr inbounds i32, ptr %p, i32 3
  %v3 = load i32, ptr %q3, align 4
  %s0 = add i32 %v0, %v1
  %s1 = add i32 %s0, %v2
  %s2 = add i32 %s1, %v3
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  %a0 = load i32, ptr %p0, align 4
  %a1 = load i32, ptr %p1, align 4
  %a2 = load i32, ptr %p2, align 4
  %a3 = load i32, ptr %p3, align 4
  %c0 = add i32 %a0, %a1
  %c1 = add i32 %c0, %a2
  %c2 = add i32 %c1, %a3
  catchret from %cp to label %done

done:
  %res = phi i32 [ %s2, %try ], [ %c2, %catch ]
  ret i32 %res
}

attributes #0 = { "async-exceptions" }
