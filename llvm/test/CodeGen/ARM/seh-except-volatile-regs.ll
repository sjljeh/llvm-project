; RUN: llc -mtriple=thumbv7-windows-msvc -O1 < %s | FileCheck %s

; Table-based SEH unwinds into an __except block restoring only callee-saved
; registers (and NOT LR, which is clobbered by unwinding). Ensure neither r1
; nor lr holds %handled across the no-call __try region.

; CHECK-LABEL: fault:
; CHECK: mov [[SAVED:r([4-9]|1[01])]], r1
; CHECK: %__except
; CHECK-NOT: [r1]
; CHECK-NOT: [lr]
; CHECK: str r{{[0-9]+}}, {{\[}}[[SAVED]]{{\]}}
define void @fault(ptr %page, ptr %handled) personality ptr @__C_specific_handler {
entry:
  %page.addr = alloca ptr, align 4
  store ptr %page, ptr %page.addr, align 4
  store i32 0, ptr %handled, align 4
  invoke void @llvm.seh.try.begin()
          to label %invoke.cont unwind label %catch.dispatch

invoke.cont:
  %p = load volatile ptr, ptr %page.addr, align 4
  store volatile i32 0, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %__try.cont unwind label %catch.dispatch

catch.dispatch:
  %0 = catchswitch within none [label %__except] unwind to caller

__except:
  %1 = catchpad within %0 [ptr null]
  catchret from %1 to label %__except2

__except2:
  store i32 1, ptr %handled, align 4
  br label %__try.cont

__try.cont:
  ret void
}

declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i32 @__C_specific_handler(...)
