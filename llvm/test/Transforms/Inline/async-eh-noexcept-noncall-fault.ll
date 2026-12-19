; RUN: opt -passes=inline -S < %s | FileCheck %s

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
