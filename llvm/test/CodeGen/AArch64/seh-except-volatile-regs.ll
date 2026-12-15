; RUN: llc -mtriple=aarch64-windows-msvc -O1 < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-windows-gnu -O1 < %s | FileCheck %s

; Table-based SEH unwinds into an __except block restoring only the standard
; AAPCS callee-saved registers (excluding LR/x30). A value used in the block
; must not come from a volatile register or LR, even when the protected region
; contains no call.

; CHECK-LABEL: fault:
; CHECK: mov [[SAVED:x(19|2[0-8])]], x1
; CHECK: %__except
; CHECK-NOT: [x1]
; CHECK-NOT: [x30]
; CHECK: str w{{[0-9]+}}, {{\[}}[[SAVED]]{{\]}}
define void @fault(ptr %page, ptr %handled) personality ptr @__C_specific_handler {
entry:
  %page.addr = alloca ptr, align 8
  store ptr %page, ptr %page.addr, align 8
  store i32 0, ptr %handled, align 4
  invoke void @llvm.seh.try.begin()
          to label %invoke.cont unwind label %catch.dispatch

invoke.cont:
  %p = load volatile ptr, ptr %page.addr, align 8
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

; With preserve_mostcc, the unwinder still follows standard AAPCS, so x1 must
; be kept in x19-x28 (not x9-x15) and x9-x15 must be saved in the prologue.
; CHECK-LABEL: fault_preserve_most:
; CHECK: stp x10, x11
; CHECK: mov [[PM_SAVED:x(19|2[0-8])]], x1
; CHECK: %__except
; CHECK-NOT: [x1]
; CHECK: str w{{[0-9]+}}, {{\[}}[[PM_SAVED]]{{\]}}
define preserve_mostcc void @fault_preserve_most(ptr %page, ptr %handled) personality ptr @__C_specific_handler {
entry:
  %page.addr = alloca ptr, align 8
  store ptr %page, ptr %page.addr, align 8
  store i32 0, ptr %handled, align 4
  invoke void @llvm.seh.try.begin()
          to label %invoke.cont unwind label %catch.dispatch

invoke.cont:
  %p = load volatile ptr, ptr %page.addr, align 8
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
