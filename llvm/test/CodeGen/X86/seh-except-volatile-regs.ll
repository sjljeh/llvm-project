; RUN: llc -mtriple=x86_64-windows-msvc -O1 < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-windows-gnu -O1 < %s | FileCheck %s

; Table-based SEH (__C_specific_handler / RtlUnwindEx) restores only the
; platform's standard Win64 C ABI callee-saved registers when resuming at an
; __except handler, even when the __try block contains no calls (e.g. under
; -fasync-exceptions).

; CHECK-LABEL: fault:
; CHECK: movq %rdx, [[SAVED:%(rbx|rsi|rdi|r12|r13|r14|r15)]]
; CHECK: %__except
; CHECK-NOT: (%rdx)
; CHECK: movl $1, ([[SAVED]])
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

; With preserve_mostcc, the unwinder still follows the standard Win64 C ABI,
; so %rdx (volatile in Win64) must be moved into a Win64 CSR and the extra
; preserve_most CSRs clobbered by RtlUnwindEx must be saved in the prologue.
; CHECK-LABEL: fault_preserve_most:
; CHECK-DAG: pushq %r10
; CHECK-DAG: pushq %rdx
; CHECK: movq %rdx, [[PM_SAVED:%(rbx|rsi|rdi|r12|r13|r14|r15)]]
; CHECK: %__except
; CHECK-NOT: (%rdx)
; CHECK: movl $1, ([[PM_SAVED]])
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
