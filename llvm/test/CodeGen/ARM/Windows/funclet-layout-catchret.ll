; RUN: llc -mtriple=thumbv7a-pc-windows-msvc -O2 < %s | FileCheck %s

; Ensure FuncletLayout does not call updateTerminator() on a CATCHRET block
; whose trailing SEH_EpilogEnd pseudo makes MachineBasicBlock::isReturnBlock()
; return false.

declare i32 @__CxxFrameHandler3(...)
declare void @always_throws()
declare void @sink(i32)

; CHECK-LABEL: test_catchret_layout:
; CHECK:       bl always_throws
; CHECK-LABEL: "?catch$5@?0?test_catchret_layout@4HA":
; CHECK:       bl sink
; CHECK:       movw r0, :lower16:$MBB0_
; CHECK:       movt r0, :upper16:$MBB0_
; CHECK:       .seh_startepilogue
; CHECK:       bx lr
; CHECK-LABEL: "?catch$6@?0?test_catchret_layout@4HA":
; CHECK:       bl sink
; CHECK:       movw r0, :lower16:$MBB0_
; CHECK:       movt r0, :upper16:$MBB0_
; CHECK:       .seh_startepilogue
; CHECK:       bx lr

define void @test_catchret_layout() personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @always_throws()
          to label %unreach1 unwind label %catch.dispatch1

unreach1:
  unreachable

catch.dispatch1:
  %cs1 = catchswitch within none [label %catch1] unwind to caller

catch1:
  %cp1 = catchpad within %cs1 [ptr null, i32 64, ptr null]
  call void @sink(i32 1) [ "funclet"(token %cp1) ]
  catchret from %cp1 to label %try.cont1

try.cont1:
  invoke void @always_throws()
          to label %unreach2 unwind label %catch.dispatch2

unreach2:
  unreachable

catch.dispatch2:
  %cs2 = catchswitch within none [label %catch2] unwind to caller

catch2:
  %cp2 = catchpad within %cs2 [ptr null, i32 64, ptr null]
  call void @sink(i32 2) [ "funclet"(token %cp2) ]
  catchret from %cp2 to label %try.cont2

try.cont2:
  ret void
}
