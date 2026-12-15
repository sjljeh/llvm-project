; RUN: llc -mtriple=i686-windows-msvc -O1 < %s | FileCheck %s

; On 32-bit x86 SEH (_except_handler3 / _except_handler4), unwinding into an
; __except handler does not restore GPRs (including callee-saved ebx/esi/edi).
; Even when the __try block contains no calls (e.g. under -fasync-exceptions),
; values live into __except must be reloaded from the stack and ebx/esi/edi
; must be saved in the prologue.

; CHECK-LABEL: _fault:
; CHECK-DAG: pushl %ebx
; CHECK-DAG: pushl %esi
; CHECK-DAG: pushl %edi
; CHECK: %__except
; CHECK: movl 12(%ebp), [[REG:%e[a-z]+]]
; CHECK: movl $1, ([[REG]])
define void @fault(ptr %page, ptr %handled) personality ptr @_except_handler3 {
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
declare i32 @_except_handler3(...)
