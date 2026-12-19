; Verify TailRecursionElimination does not mark potentially throwing calls
; (direct or indirect, even with a call-site nounwind attribute) as 'tail'
; inside msvc-cxx-eh-noexcept functions, while still marking nounwind callees.
; RUN: opt -passes=tailcallelim -S < %s | FileCheck %s

declare i32 @__CxxFrameHandler4(...)
declare i32 @may_throw(i32)
declare i32 @cannot_throw(i32) nounwind

define i32 @noexcept_direct(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @noexcept_direct(
; CHECK-NEXT:    %r = call i32 @may_throw(i32 %x)
; CHECK-NEXT:    ret i32 %r
  %r = call i32 @may_throw(i32 %x)
  ret i32 %r
}

define i32 @noexcept_callsite_nounwind(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @noexcept_callsite_nounwind(
; CHECK-NEXT:    %r = call i32 @may_throw(i32 %x) #[[NW:[0-9]+]]
; CHECK-NEXT:    ret i32 %r
  %r = call i32 @may_throw(i32 %x) nounwind
  ret i32 %r
}

define i32 @noexcept_indirect(ptr %fn, i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @noexcept_indirect(
; CHECK-NEXT:    %r = call i32 %fn(i32 %x)
; CHECK-NEXT:    ret i32 %r
  %r = call i32 %fn(i32 %x)
  ret i32 %r
}

define i32 @noexcept_callee_nounwind(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @noexcept_callee_nounwind(
; CHECK-NEXT:    %r = tail call i32 @cannot_throw(i32 %x)
; CHECK-NEXT:    ret i32 %r
  %r = call i32 @cannot_throw(i32 %x)
  ret i32 %r
}
