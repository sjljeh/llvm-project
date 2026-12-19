; RUN: opt -passes='lower-trapping-eh,dse' -S < %s | FileCheck %s

; Single-entry-store exemption in isAllocaObservableInAsyncEH
; is valid for Mem2Reg/SROA promotion, NOT for isNotVisibleOnUnwind: DSE must
; NOT delete a live store to an alloca read by an in-function catchpad when a
; faulting load precedes lifetime.end.

declare i32 @__CxxFrameHandler3(...)
declare void @bar()
declare void @use(i32)
declare void @llvm.lifetime.start.p0(ptr captures(none))
declare void @llvm.lifetime.end.p0(ptr captures(none))

define void @test_single_store_alloca_unwind(ptr %p) personality ptr @__CxxFrameHandler3 {
entry:
  %x = alloca i32, align 4
  call void @llvm.lifetime.start.p0(ptr %x)
  store i32 42, ptr %x, align 4
  %v = load i32, ptr %p, align 4
  call void @llvm.lifetime.end.p0(ptr %x)
  invoke void @bar()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %loaded = load i32, ptr %x, align 4
  call void @use(i32 %loaded) [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

exit:
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}

; CHECK-LABEL: define void @test_single_store_alloca_unwind(
; CHECK: store volatile i32 42, ptr %x, align 4
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
