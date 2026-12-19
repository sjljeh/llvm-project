; REQUIRES: arm-registered-target
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify that ARM32 Windows SEH covers both __rt_sdiv and the cold __brkdiv0
; trap block emitted by EmitLowered__dbzchk inside .seh_handlerdata ranges,
; for both seh.try.begin/end regions and direct invoke @llvm.trapping.sdiv.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i32 @llvm.trapping.sdiv.i32(i32, i32)

define i32 @arm32_seh_div0(i32 %a) "trapping-eh" null_pointer_is_valid personality ptr @__C_specific_handler {
; CHECK-LABEL: arm32_seh_div0:
; CHECK:       cbz r0, [[TRAP:.*]]
; CHECK:       [[RT_START:\$Mtmp[0-9]+]]:
; CHECK:       bl __rt_sdiv
; CHECK:       [[RT_END:\$Mtmp[0-9]+]]:
; CHECK:       [[TRAP]]:
; CHECK-NEXT:  [[BRK_START:\$Mtmp[0-9]+]]:
; CHECK-NEXT:  __brkdiv0
; CHECK-NEXT:  [[BRK_END:\$Mtmp[0-9]+]]:
; CHECK:       .seh_handlerdata
; CHECK:       .long [[BRK_START]](imgrel)
; CHECK-NEXT:  .long [[BRK_END]](imgrel)
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  %q = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  %res = phi i32 [ %q, %try.body ], [ 42, %catch ]
  ret i32 %res
}

define i32 @arm32_invoke_trapping_div0(i32 %a) "trapping-eh" null_pointer_is_valid personality ptr @__C_specific_handler {
; CHECK-LABEL: arm32_invoke_trapping_div0:
; CHECK:       [[INV_START:\$Mtmp[0-9]+]]:
; CHECK:       cbz r0, [[INV_TRAP:.*]]
; CHECK:       bl __rt_sdiv
; CHECK:       [[INV_END:\$Mtmp[0-9]+]]:
; CHECK:       [[INV_TRAP]]:
; CHECK-NEXT:  [[INV_BRK_START:\$Mtmp[0-9]+]]:
; CHECK:       __brkdiv0
; CHECK:       [[INV_BRK_END:\$Mtmp[0-9]+]]:
; CHECK:       .seh_handlerdata
; CHECK:       .long [[INV_START]](imgrel)
; CHECK-NEXT:  .long [[INV_END]](imgrel)
; CHECK:       .long [[INV_BRK_START]](imgrel)
; CHECK-NEXT:  .long [[INV_BRK_END]](imgrel)
entry:
  %q = invoke i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 42

exit:
  ret i32 %q
}
