; RUN: opt -passes='lower-trapping-eh,inline' -S < %s | FileCheck %s

; InlineFunction::CanInlineCallSite (HasMSVCXXNoexceptBoundary)
; must NOT inline a `msvc-cxx-eh-noexcept` async-EH callee containing non-call
; faulting instructions (such as `*p`) into a caller's `invoke` / `try` block
; (even when the caller is also `msvc-cxx-eh-noexcept`), otherwise the hardware
; fault is caught by the caller's catch block instead of terminating.

declare i32 @__CxxFrameHandler3(...)

define internal i32 @noexcept_fault(ptr %p) "async-exceptions" "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @caller(ptr %p) "async-exceptions" "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  %r = invoke i32 @noexcept_fault(ptr %p)
          to label %exit unwind label %cs

cs:
  %c = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %c [ptr null, i32 64, ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 -1

exit:
  ret i32 %r
}

; CHECK-LABEL: define i32 @caller(
; CHECK: invoke i32 @noexcept_fault(ptr %p)

; Volatile and atomic memory ops remain plain instructions after LowerTrappingEH
; and must still prevent inlining a msvc-cxx-eh-noexcept async-EH callee into a
; caller's try/invoke scope.
define internal void @noexcept_volatile_store(ptr %p) "async-exceptions" "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  store volatile i32 1, ptr %p, align 4
  ret void
}

define internal i32 @noexcept_atomicrmw(ptr %p) "async-exceptions" "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  %v = atomicrmw add ptr %p, i32 1 seq_cst, align 4
  ret i32 %v
}

define i32 @caller_volatile_atomic(ptr %p) "async-exceptions" "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @caller_volatile_atomic(
; CHECK: invoke void @noexcept_volatile_store(ptr %p)
; CHECK: invoke i32 @noexcept_atomicrmw(ptr %p)
entry:
  invoke void @noexcept_volatile_store(ptr %p)
          to label %cont unwind label %cs

cont:
  %r = invoke i32 @noexcept_atomicrmw(ptr %p)
          to label %exit unwind label %cs

cs:
  %c = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %c [ptr null, i32 64, ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 -1

exit:
  ret i32 %r
}
