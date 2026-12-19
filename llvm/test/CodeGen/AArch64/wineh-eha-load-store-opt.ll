; RUN: opt -mtriple=aarch64-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=aarch64-pc-windows-msvc -O2 | FileCheck %s

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin() nounwind
declare void @llvm.seh.try.end() nounwind

; Under "async-exceptions", AArch64LoadStoreOptimizer must not pair consecutive
; stores into `stp` (guard-page partial-store hazard) or pair loads across
; intervening observable stores into `ldp`.

define i32 @async_no_pair_interleaved(ptr noalias %out, ptr noalias %p) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: async_no_pair_interleaved:
; CHECK:       .seh_endprologue
; CHECK:       str w{{[0-9]+}}, [x{{[0-9]+}}]
; CHECK-NOT:   ldp w{{[0-9]+}}, w{{[0-9]+}}, [x{{[0-9]+}}]
; CHECK:       ldr w{{[0-9]+}}, [x{{[0-9]+}}]
; CHECK:       str w{{[0-9]+}}, [x{{[0-9]+}}]
; CHECK:       ldr w{{[0-9]+}}, [x{{[0-9]+}}, #4]
; CHECK:       .seh_startepilogue
entry:
  store i32 0, ptr %out, align 4
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  store i32 1, ptr %out, align 4
  %v0 = load i32, ptr %p, align 4
  store i32 2, ptr %out, align 4
  %p1 = getelementptr inbounds i32, ptr %p, i64 1
  %v1 = load i32, ptr %p1, align 4
  %sum = add i32 %v0, %v1
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  %cval = load i32, ptr %out, align 4
  catchret from %cp to label %done

done:
  %res = phi i32 [ %sum, %try ], [ %cval, %catch ]
  ret i32 %res
}

define void @async_no_stp_pair(ptr %p) #0 personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: async_no_stp_pair:
; CHECK:       .seh_endprologue
; CHECK-NOT:   stp w{{[0-9]+}}, w{{[0-9]+}}, [x0]
; CHECK:       str w{{[0-9]+}}, [x0]
; CHECK:       str w{{[0-9]+}}, [x0, #4]
; CHECK:       .seh_startepilogue
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %catch.dispatch

try:
  store i32 11, ptr %p, align 4
  %p1 = getelementptr inbounds i32, ptr %p, i64 1
  store i32 22, ptr %p1, align 4
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %done

done:
  ret void
}

; Without "async-exceptions", normal pairing into `stp` remains enabled.
define void @sync_allows_stp_pair(ptr %p, i32 %a, i32 %b) {
; CHECK-LABEL: sync_allows_stp_pair:
; CHECK:       stp w1, w2, [x0]
; CHECK:       ret
entry:
  store i32 %a, ptr %p, align 4
  %p1 = getelementptr inbounds i32, ptr %p, i64 1
  store i32 %b, ptr %p1, align 4
  ret void
}

attributes #0 = { "async-exceptions" }
