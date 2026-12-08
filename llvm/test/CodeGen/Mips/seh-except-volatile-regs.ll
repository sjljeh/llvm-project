; RUN: llc -mtriple=mipsel-windows-msvc -O1 < %s | FileCheck %s

; Table-based SEH unwinds into an __except block restoring only O32
; callee-saved registers ($16-$23), excluding $ra. %handled must not stay in
; volatile $5 across the no-call __try region.

; CHECK-LABEL: fault:
; CHECK: move [[SAVED:\$(1[6-9]|2[0-3])]], $5
; CHECK: %__except
; CHECK-NOT: 0($5)
; CHECK-NOT: 0($ra)
; CHECK: sw ${{[0-9]+}}, 0([[SAVED]])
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
